// Convert packaged Switch 2 texture mip writes in place on CPU (swapping bytes
// +0x20..+0x40 with +0x40..+0x60 in every 128-byte block) and clean the data
// cache (dc cvac + dsb sy) inside FNVNTexture::Unlock and UnlockStaging.
// Doing the conversion directly here instead of calling
// nvnMemoryPoolFlushMappedRange avoids two runtime pitfalls on UE5 streaming
// textures: (1) AsyncReallocateTexture2D uses CopyTextureToTexture for existing
// mips, which causes raw_drop() to evict the texture before mip 0 is unlocked,
// and (2) out-of-order/gapped mip flushes trigger raw_flush split-range
// double-swaps.
// Relays in inter-function udf #0 padding around main+0x48001a4 keep every
// ARM64 B/BL within +/-128 MiB of both main+0x147cxxx and patch area 1.
//! base = 0x240
//! patch = main+0x48001a4 0x00000000 b:{unlock_direct} Relay to cave unlock_direct
//! patch = main+0x48001a8 0x00000000 b:{unlock_staging} Relay to cave unlock_staging
//! patch = main+0x48001ac 0x00000000 b:main+0x147cac8 Relay back to Unlock
//! patch = main+0x48001b0 0x00000000 b:main+0x147ced0 Relay back to UnlockStaging
//! patch = main+0x48001b4 0x00000000 b:main+0x147d420 Relay to PackagedLock
//! patch = main+0x147cac4 0x37081528 b:main+0x48001a4 Packaged texture Unlock convert
//! patch = main+0x147cecc 0x37080c48 b:main+0x48001a8 Packaged texture UnlockStaging convert

unlock_direct:
    tbnz w8, #1, direct_flush
    b main_48001ac
direct_flush:
    mov x2, x1
    b flush_packaged

unlock_staging:
    tbnz w8, #1, flush_packaged
    b main_48001b0

flush_packaged:
    cbz x2, bail
    stp x29, x30, [sp, #-0x40]!
    mov x29, sp
    stp x19, x20, [sp, #0x10]
    mov x19, x0
    mov x20, x2
    ldr x8, [x19]
    ldr x8, [x8, #0x18]
    blr x8
    ldp w12, w11, [x20, #8]
    mov w10, #6
    ldrb w8, [x0, #0x32]
    madd w10, w11, w10, w12
    sub w9, w8, #3
    cmp w8, #1
    csel w8, w11, wzr, eq
    cmp w9, #2
    csel w2, w10, w8, lo
    ldr x19, [x19, #0x68]
    cbz x19, done
    mov x0, x19
    ldr w1, [x20, #0x10]
    add x8, sp, #0x20
    bl main_48001b4
    ldp x9, x10, [sp, #0x20]
    cbz x9, done
    cbz x10, done
    tst x9, #0x7f
    b.ne flush_tail
    cmp x10, #0x80
    b.lo flush_tail
swap_loop:
    ldp x11, x12, [x9, #0x20]
    ldp x13, x14, [x9, #0x40]
    stp x13, x14, [x9, #0x20]
    stp x11, x12, [x9, #0x40]
    ldp x11, x12, [x9, #0x30]
    ldp x13, x14, [x9, #0x50]
    stp x13, x14, [x9, #0x30]
    stp x11, x12, [x9, #0x50]
    dc cvac, x9
    add x11, x9, #0x40
    dc cvac, x11
    add x9, x9, #0x80
    sub x10, x10, #0x80
    cmp x10, #0x80
    b.hs swap_loop
flush_tail:
    cbz x10, sync_mem
    add x11, x9, x10
    and x9, x9, #-64
tail_loop:
    dc cvac, x9
    add x9, x9, #0x40
    cmp x9, x11
    b.lo tail_loop
sync_mem:
    dsb sy
done:
    ldp x19, x20, [sp, #0x10]
    ldp x29, x30, [sp], #0x40
bail:
    ret
