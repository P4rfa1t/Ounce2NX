// Pokopia: areas unpack and saves pack faster. The code is
// games/pokopia/asm/packing.inc, the same for every version; here are its places
// in this one. Source of patches/90-packing.ini: run scripts/o2n_cave.py on this
// file after a change to either.
//! base = 0x3510
//! patch = main+0x1365360 0xd503237f b:{inflate_symbols} unpacking
//! patch = main+0x1ff76f4 0xaa1803e1 0x52880001 unpacking: the last full piece gets the room its buffer has
//! patch = main+0x13626a0 0xd3507c08 b:{adler} checksum of packed data
//! patch = main+0x1362420 0xa9bf4ff4 b:{longest_match} packing: the longest match
//! patch = main+0x135f660 0x6ea56c22 b:{table_on_1} packing: move the first table on
//! patch = main+0x135f700 0x6ea56c22 b:{table_on_2} packing: move the second table on

.macro GAME_INFLATE
    .inst   0xd503237f              // the instruction the patch took: pacibsp
    b       main_1365364
.endm
.macro GAME_ADLER
    ubfx    x8, x0, #16, #16        // as above
    b       main_13626a4
.endm
.macro GAME_TABLE_1
    b       main_135f68c
.endm
.macro GAME_TABLE_2
    b       main_135f72c
.endm

    .include "packing.inc"
