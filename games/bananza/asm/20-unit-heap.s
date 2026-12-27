// Bananza: unit heaps that link their units only as they are handed out.
// Source of patches/20-unit-heap.ini: run scripts/o2n_cave.py on this file
// after a change.
//
// The game's unit heap (made by main+0x401c40, emptied again by FreeAll
// main+0x1a9d344) links every unit into its free list when it is made: a
// next pointer in each unit's first word. The terrain's heaps are the ones
// made so (raw data of 4 KiB units, Hermite data of 4.5 KiB, octree nodes
// of 112 bytes, 200 to 420 MiB each, and the display meshes), so making
// them maps all of their memory at once: about 1 GiB more mapped on
// entering normal play, enough to run out of memory while loading.
//
// Here nothing links the units never handed out: the list ends at the first
// of them. Unit 0 is kept back and holds that unit's address and a mark
// (its own address ^ 0x5555555555555555). A taker whose unit is the one
// unit 0 names goes on to the unit behind it in memory, and unit 0 names
// that one from then on; any other unit was given back and holds its next
// pointer, as the game's units do. Giving a unit back is the game's own
// code: the unit's next pointer names the list's first unit, and unit 0's
// moves on only while that is the list's first. Once every other unit was
// handed out, unit 0 loses the mark and goes on the list as its last unit,
// so the heap holds as many units as the game's and its free bytes are
// right throughout. Heaps of under 3 units or of units under 16 bytes are
// linked the game's way, unit 0 without a mark.
//
// The heap's lock is held at all these places, and threads that want a unit
// meanwhile spin for it. So a unit never handed out is not touched here:
// its first touch maps memory, and the thread may wait for that.
//
// The compiler built the allocation (main+0x13e88c) into 18 more functions,
// 23 places in all, and each needs its patch. Without one, the place reads
// a next pointer nobody wrote, takes the list for empty after one unit and
// gets every further unit from the heap the terrain's heaps lie in. That
// holds the lock through a slow search, and it fills the room the game
// needs there for the terrain's culling buffers. After each place the game
// needs x9 and its saved registers only, so the code here is free to use
// x10 to x15, x30 and the flags.

//! base = 0x700
//! patch = main+0x401da0 0x5100056a b:{make} unit heap made: link lazily
//! patch = main+0x1a9d3d4 0x5100056a b:{free_all} unit heap emptied: link lazily
//! patch = main+0x13e934 0xf94002c8 bl:{x19_x22} unit heap alloc
//! patch = main+0x1612c 0xf9400328 bl:{x24_x25} unit heap alloc in the octree build
//! patch = main+0x164b8 0xf9400008 bl:{x23_x0} unit heap alloc in the octree build
//! patch = main+0x173b60 0xf9400348 bl:{x25_x26} unit heap alloc built in
//! patch = main+0x174a5c 0xf94002e8 bl:{x22_x23} unit heap alloc built in
//! patch = main+0x174ac0 0xf94002e8 bl:{x20_x23} unit heap alloc built in
//! patch = main+0x174b24 0xf94002a8 bl:{x20_x21} unit heap alloc built in
//! patch = main+0x175e7c 0xf94002e8 bl:{x22_x23} unit heap alloc built in
//! patch = main+0x175ee0 0xf94002e8 bl:{x21_x23} unit heap alloc built in
//! patch = main+0x184da4 0xf9400108 bl:{x19_x8} unit heap alloc built in
//! patch = main+0x194d54 0xf94002c8 bl:{x21_x22} unit heap alloc built in
//! patch = main+0x19fc4c 0xf9400268 bl:{x20_x19} unit heap alloc in aligned new
//! patch = main+0x207600 0xf9400328 bl:{x24_x25} unit heap alloc built in
//! patch = main+0x2086bc 0xf94002a8 bl:{x20_x21} unit heap alloc in new[]
//! patch = main+0x262410 0xf94002a8 bl:{x20_x21} unit heap alloc in new
//! patch = main+0x2878b0 0xf9400348 bl:{x25_x26} unit heap alloc built in
//! patch = main+0x287db0 0xf9400328 bl:{x24_x25} unit heap alloc built in
//! patch = main+0x2890fc 0xf94002c8 bl:{x21_x22} unit heap alloc built in
//! patch = main+0x28a51c 0xf9400328 bl:{x20_x25} unit heap alloc built in
//! patch = main+0x28bc44 0xf94002c8 bl:{x21_x22} unit heap alloc in new from a heap
//! patch = main+0x3df9a4 0xf94002c8 bl:{x21_x22} unit heap alloc built in
//! patch = main+0x40b610 0xf94002e8 bl:{x22_x23} unit heap alloc built in
//! patch = main+0x4a9f94 0xf9400308 bl:{x23_x24} unit heap alloc built in
//! patch = main+0x4c0c48 0xf94002c8 bl:{x21_x22} unit heap alloc built in
    .text
    .global make
    .global free_all
    .p2align 4

// x8 the first unit, x9 the unit size in words, w11 the unit count. Sets up
// unit 0 and the list, or goes on in the game's code at \game_way.
.macro link heap, game_way
    sub     w10, w11, #1            // the replaced word
    sbfiz   x12, x9, #3, #32        // the unit size
    cmp     w11, #3
    ccmp    x12, #16, #8, ge
    b.lt    1f
    add     x13, x8, x12            // unit 1: the first one handed out
    eor     x14, x8, #0x5555555555555555
    stp     x13, x14, [x8]          // unit 0: that unit, the mark
    str     x13, [\heap, #232]      // the list: unit 1
    b       3f
1:  cbz     w11, 2f
    cmp     x12, #16
    b.lt    2f
    str     xzr, [x8, #8]           // unit 0 in the list: no stale mark
2:  b       \game_way
3:
.endm

make:                               // heap x20
    link    x20, main_401da4
    mov     x0, x19
    mov     x1, x20
    b       main_401e24

free_all:                           // heap x19
    link    x19, main_1a9d3d8
    b       main_1a9d408

// The heap in x10, the list's first unit in x11: the one after it to x8.
take:
    ldr     x12, [x10, #208]        // unit 0
    ldp     x13, x14, [x12]         // the first unit never handed out, the mark
    cmp     x13, x11
    b.ne    1f
    eor     x14, x14, x12
    eor     x14, x14, #0x5555555555555555
    cbnz    x14, 1f                 // a heap linked the game's way
    ldr     w14, [x10, #204]        // the unit size
    ldr     x15, [x10, #216]        // the area's size
    add     x8, x13, x14            // the unit behind it
    add     x15, x12, x15           // the area's end
    sub     x15, x15, x8
    cmp     x15, x14
    b.lo    2f                      // no room for that one
    str     x8, [x12]
    ret
1:  ldr     x8, [x11]               // the replaced word: a unit given back
    ret
2:  stp     xzr, xzr, [x12]         // unit 0, the list's last: no next, no mark
    mov     x8, x12
    ret

// One entry for each pair of registers the places hold the heap and the
// unit in.
.macro entry heap, unit
    .global \heap\()_\unit
\heap\()_\unit:
    mov     x10, \heap
    mov     x11, \unit
    b       take
.endm

    entry   x19, x8
    entry   x19, x22
    entry   x20, x19
    entry   x20, x21
    entry   x20, x23
    entry   x20, x25
    entry   x21, x22
    entry   x21, x23
    entry   x22, x23
    entry   x23, x0
    entry   x23, x24
    entry   x24, x25
    entry   x25, x26
