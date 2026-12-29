// Pokopia: a faster last step of the sound decoder (0x137e914 on). The code is
// games/pokopia/asm/sound-decoder.inc, the same for every version; here are
// its places in this one. Source of patches/81-sound-decoder.ini: run
// scripts/o2n_cave.py on this file after a change to either.

//! base = 0xcc0
//! patch = @audio:fast main+0x137e914 0x940007c3 b:{imdct} sound decoder: transform and window

.macro IMDCT_DONE
    b       main_137e9c0
.endm

    .include "sound-decoder.inc"
