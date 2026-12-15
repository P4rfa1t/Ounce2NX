// Profile 5 initializes two independent fields with one 64-bit store.
// Keep +0x2c and set only the character shadow map scale at +0x30.
// The game derives both allocation and per-slot size from this scale.

//! base = 0x60
//! option = env:full off Character shadows: Full (2048)
//! option = env:half on Character shadows: Half (1024)
//! option = env:quarter off Character shadows: Quarter (512)
//! option = env:eighth off Character shadows: Eighth (256)
//! note = env:full Original character shadow resolution
//! note = env:half Half the original side length per character shadow map
//! note = env:quarter One quarter of the original side length per character shadow map
//! note = env:eighth One eighth of the original side length per character shadow map
//! patch = @env:half main+0xaa97bc 0xf802c117 b:{half} profile 5 character shadow map scale
//! patch = @env:quarter main+0xaa97bc 0xf802c117 b:{quarter} profile 5 character shadow map scale
//! patch = @env:eighth main+0xaa97bc 0xf802c117 b:{eighth} profile 5 character shadow map scale
    .text
half:
    movz    w12, #0x3f00, lsl #16
    b       store_scale
quarter:
    movz    w12, #0x3e80, lsl #16
    b       store_scale
eighth:
    movz    w12, #0x3e00, lsl #16
store_scale:
    str     w23, [x8, #0x2c]
    str     w12, [x8, #0x30]
    b       main_aa97c0
