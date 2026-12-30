// UEngine reference initialization. Reflection gives both +2a8 and
// +348 the same class getter (+3ec0b40). The default texture load at
// +3ba5d30 and the kernel load at +3ba6030 also request the same class
// (+3ec3208) from the same loader (+1bacba0).
//
// +3ba601c already bypasses this hook for a populated kernel. Reuse
// the default only if present. Rejoin at the original assignment so
// the null check, object rooting and path cleanup all run as usual.
//! base = 0x980
//! option = bloom_kernel on Reuse the default texture for FFT bloom
//! note = bloom_kernel Avoid loading a separate kernel. Disable if convolution bloom looks incorrect.
//! patch = @bloom_kernel main+0x3ba6020 0xb85c03a8 b:{kernel} Reuse a loaded default texture
kernel:
    ldr x0, [x19, #0x2a8]
    cbz x0, load_kernel
    b main_3ba6054
load_kernel:
    ldur w8, [x29, #-0x40]
    b main_3ba6024
