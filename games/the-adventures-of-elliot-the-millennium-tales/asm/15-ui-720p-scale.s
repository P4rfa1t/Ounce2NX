// UUserInterfaceSettings::GetDPIScaleBasedOnSize, after the raw curve cache.
// The default game scale leaves the hook out.
//! base = 0x3c0
//! patch = @uiscale:106 main+0x32fbefc 0xa9424ff4 b:{scale106} Multiply UMG DPI by 1.06 at 1280x720
//! patch = @uiscale:110 main+0x32fbefc 0xa9424ff4 b:{scale110} Multiply UMG DPI by 1.10 at 1280x720

scale106:
    ldr s2, factor106
    b check_size
scale110:
    ldr s2, factor110
check_size:
    // x20 still holds the requested FIntPoint, even on a cache miss.
    mov x9, #1280
    movk x9, #720, lsl #32
    cmp x20, x9
    ldp x20, x19, [sp, #0x20]
    b.ne original

    // Replay the application scale and 0.01 floor before scaling the result.
    fmul s0, s0, s1
    fmov s1, w8
    ldp x29, x30, [sp, #0x10]
    fmaxnm s0, s0, s1
    fmul s0, s0, s2
    b main_32fbf10
original:
    b main_32fbf00

factor106:
    .float 1.06
factor110:
    .float 1.10
