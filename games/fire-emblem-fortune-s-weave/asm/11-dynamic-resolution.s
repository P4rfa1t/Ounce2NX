// Update the pending 3D size inside Renderer::ApplyResolution, so the
// registered frame callback and the startup call use the new size.
// The prologue has already saved the return address and callee-saved registers.

//! base = 0x0
//! patch = main+0x64a684 0xb974000c b:{entry} renderer: apply the live scene size
//! scene_size = cave+0x50 0x0 0x0 live.lo renderer: live scene size address low half
//! scene_size = cave+0x54 0x0 0x0 live.hi renderer: live scene size address high half
    .text
entry:
    cbz     x0, done
    ldr     x8, [x0, #0x40e8]
    cbz     x8, done
    ldr     x9, entry + 0x50
    cbz     x9, done
    ldar    x10, [x9]
    mov     w11, w10
    lsr     x12, x10, #32
    cbz     w11, done
    cbz     w12, done
    ldr     w13, [x0, #0x3410]
    ldr     w14, [x0, #0x3414]
    cmp     w11, w13
    b.hi    done
    cmp     w12, w14
    b.hi    done
    str     w11, [x0, #0x3408]
    str     w12, [x0, #0x340c]
done:
    ldr     w12, [x0, #0x3400]
    b       main_64a688
