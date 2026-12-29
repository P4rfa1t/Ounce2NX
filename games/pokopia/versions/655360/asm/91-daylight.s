// Pokopia: the daylight under roofs is worked out faster. The code is
// games/pokopia/asm/daylight.inc, the same for every version; here are its
// places in this one. Source of patches/91-daylight.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x3a70
//! patch = main+0x503c04 0xaa0103e2 b:{edge_heights} daylight: heights with an edge
//! patch = main+0x503c10 0xf102005f 0xeb1e005f daylight: end at the last of them
//! patch = main+0x503860 0x8b110a53 b:{brightest} daylight: the brightest edge
//! patch = main+0x190aa0 0xaa1f03ed b:{pack_1} daylight: pack the result
//! patch = main+0x18f160 0xaa1f03ed b:{pack_2} daylight: pack the result, second place

.macro EDGES_SEARCH
    b       main_503c18
.endm
.macro EDGES_NEXT
    b       main_503be0
.endm
.macro BRIGHT_TRY
    b       main_503864
.endm
.macro BRIGHT_NEXT
    b       main_503804
.endm
.macro PACKED_1
    b       main_190b38
.endm
.macro PACKED_2
    b       main_18f1f8
.endm

    .include "daylight.inc"
