// Pokopia: long tables are not walked for nothing. The code is
// games/pokopia/asm/walks.inc, the same for every version; here are its places
// in this one. Source of patches/88-walks.ini: run scripts/o2n_cave.py on this
// file after a change to either.
//! base = 0x920
//! patch = main+0x20162c 0x941c224d 0xd503201f table walks: no count of placed objects each frame
//! patch = main+0x530154 0xb8696909 bl:{count_read} table walks: count when it is read
//! patch = main+0x8d6868 0x14000004 b:{table_clear} table walks: clear used entries only

// the manager of the placed objects, in the root object
.macro WALKS_OBJECTS reg, root
    add     \reg, \root, #0x9f, lsl #12
    add     \reg, \reg, #0x850
.endm
.macro WALKS_COUNT
    bl      main_909f60
.endm
// where the count is in the root object
.macro WALKS_COUNT_FIELD reg
    mov     \reg, #0x478
    movk    \reg, #0x58, lsl #16
.endm
// the check's own read
.macro WALKS_COUNT_READ
    ldr     w9, [x8, x9]
.endm
.macro WALKS_TABLE_DONE
    b       main_8d688c
.endm
// this version's table of numbers has 64 entries
.set WALKS_IDS, 0

    .include "walks.inc"
