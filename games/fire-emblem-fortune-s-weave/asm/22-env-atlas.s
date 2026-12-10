// Profile 5 initializes two independent fields with one 64-bit store.
// Keep +0x2c and set only the character shadow map scale at +0x30.
// The game derives both allocation and per-slot size from this scale.

//! base = 0x60
//! option = env:full off Character shadows: Full (2048)
//! option = env:half on Character shadows: Half (1024)
//! note = env:full Original character shadow resolution
//! note = env:half Half the original side length per character shadow map
//! patch = @env:half main+0xaa97bc 0xf802c117 b:{entry} profile 5 character shadow map scale
    .text
entry:
    str     w23, [x8, #0x2c]
    movz    w12, #0x3f00, lsl #16
    str     w12, [x8, #0x30]
    b       main_aa97c0
