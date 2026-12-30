// +29f9180 returns the requested scene extent after resize policy and
// history. Floor each axis before +1ffe700 rounds it to four pixels.
// +29f9a78 and +29f9a8c compare this local pair with the allocated size.
// Leave view rectangles, empty requests and larger captures alone.
//! base = 0x940
//! option = targets_floor on Keep scene targets at least 720p
//! note = targets_floor At 720p output, reduce buffer resizing at the cost of higher memory use.
//! patch = @targets_floor main+0x29f98c4 0xf81f03a0 b:{floor_extent} Floor scene allocation before alignment
floor_extent:
    // 15-ue-output sets cave+8/+12 only for output:720.
    ldr x8, .-0x938
    cbz x8, store
    cbz w0, store
    lsr x9, x0, #32
    cbz w9, store
    cmp w0, w8
    csel w0, w0, w8, hs
    lsr x8, x8, #32
    cmp w9, w8
    csel w9, w9, w8, hs
    orr x0, x0, x9, lsl #32
store:
    stur x0, [x29, #-0x10]
    b main_29f98c8
