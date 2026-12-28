// Pokopia: what is in view is worked out for several planes and corners at a
// time. The code is games/pokopia/asm/shapes.inc, the same for every version;
// here are its places in this one. Source of patches/89-shapes.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x3180
//! patch = main+0x18d4df8 0xd503237f b:{box_in_view} view test: a box
//! patch = main+0x18d4bb8 0xd503237f b:{ball_in_view} view test: a ball
//! patch = main+0x10ecf00 0xad404eb2 b:{shadow_box} view test: the box with its shadow

.macro SHAPES_SHADOW_DONE
    b       main_10ed1fc
.endm

    .include "shapes.inc"
