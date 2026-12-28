// Pokopia: long tables are not walked for nothing. The code is
// games/pokopia/asm/walks.inc, the same for every version; here are its places
// in this one. Source of patches/88-walks.ini: run scripts/o2n_cave.py on this
// file after a change to either.
//! base = 0x920
//! patch = main+0x218a2c 0x941ece85 0xd503201f table walks: no count of placed objects each frame
//! patch = main+0x594380 0xb8696914 bl:{count_read} table walks: count when it is read
//! patch = main+0x992668 0x14000004 b:{table_clear} table walks: clear used entries only
//! patch = main+0x28bd68 0x14000004 b:{ids_find} table walks: look for a number

// the manager of the placed objects, in the root object
.macro WALKS_OBJECTS reg, root
    add     \reg, \root, #0xa7, lsl #12
    add     \reg, \reg, #0xf00
.endm
.macro WALKS_COUNT
    bl      main_9cc440
.endm
// where the count is in the root object
.macro WALKS_COUNT_FIELD reg
    mov     \reg, #0xd3d8
    movk    \reg, #0x5c, lsl #16
.endm
// the check's own read; w0 is set already for the call after it
.macro WALKS_COUNT_READ
    ldr     w20, [x8, x9]
    mov     w0, wzr
.endm
.macro WALKS_TABLE_DONE
    b       main_99268c
.endm
.set WALKS_IDS, 1
.macro WALKS_IDS_DONE
    b       main_28bdec
.endm

    .include "walks.inc"
