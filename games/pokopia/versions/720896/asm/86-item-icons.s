// Pokopia: longer pauses while the item icons load. The code is
// games/pokopia/asm/item-icons.inc, the same for every version; here are its
// places in this one. Source of patches/86-item-icons.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x700
//! patch = main+0x937b18 0x14000006 b:{icons_start} item icons: the first pause of a batch
//! patch = main+0x937c50 0x9424f8bd bl:{icons_pause} item icons: pause between two looks

// w = the pause in nanoseconds
.macro ICONS_NS reg, ns
    mov     \reg, #(\ns & 0xffff)
    movk    \reg, #(\ns >> 16), lsl #16
.endm
.macro ICONS_LOOP
    b       main_937b30
.endm
// nn::os::SleepThread
.macro ICONS_SLEEP
    b       main_288c190
.endm

    .include "item-icons.inc"
