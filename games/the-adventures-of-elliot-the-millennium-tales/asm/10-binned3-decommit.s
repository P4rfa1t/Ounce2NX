// Only one padding word remains before main+0x48001c0. Use the gap
// after the RETAB at main+0x4800640 for the return and call relays.
//! base = 0x340
//! option = decommit:on on Binned3 OS page release (Recommended)
//! option = decommit:off off Binned3 OS page release: Game's choice
//! note = decommit:on Request 8 MiB back as soon as pending pages reach 16 MiB. Reusing pages may take longer.
//! note = decommit:off Keep the game's original demand-driven page release policy.
//! patch = main+0x48001bc 0x00000000 b:{binned3_decommit} Relay to Binned3 page release
//! patch = main+0x4800644 0x00000000 b:main+0x147e4 Resume the original epilogue
//! patch = main+0x4800648 0x00000000 b:main+0x28d00 Release pending pages
//! patch = @decommit:on main+0x147e0 0xaa1503e0 b:main+0x48001bc Check pending bytes before unlock

binned3_decommit:
    // At 16 MiB or more pending, request 8 MiB via the relay to main+0x28d00.
    lsr x9, x8, #20
    cmp x9, #16
    b.lo done

    // The outer lock is held. The original epilogue reloads x19 and LR.
    mov x19, x8
    sub sp, sp, #16
    strb wzr, [sp]
    add x0, x21, #0x38
    mov x1, #0x800000
    mov x2, sp
    bl main_4800648
    add sp, sp, #16

    // Whole runs may exceed the request. The store at main+0x147e8
    // publishes x8, including the bytes just added at main+0x147dc.
    ldr x9, [x21, #0x20]
    add x9, x9, x0
    str x9, [x21, #0x20]
    subs x8, x19, x0
    csel x8, x8, xzr, hs
done:
    mov x0, x21
    b main_4800644
