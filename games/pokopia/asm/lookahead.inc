// Pokopia: data the next steps need is fetched ahead. For the places see the
// file that includes this one.
//
// The game goes through its tables of placed objects and lists of characters
// several times a frame. They are larger than the caches, so nearly every step
// waits for memory. The code here does the same steps in the same order and
// tells the processor some steps early which memory comes next. Such a hint
// (prfm) has no other effect, also with an address that does not exist. What
// it loads itself through a pointer, the game loads for the same object a
// moment later.
//
// A placed object (0x1e0 bytes; 10000 places, one after another):
//   +188  below 10000 when the place is in use
//   +200  its model's holder, which has the model at +40
//   +256  flags, bit 7: has a model

    .equ    OBJECT, 0x1e0
    .equ    OBJECT_KIND, 188
    .equ    OBJECT_KIND_LINE, 184
    .equ    OBJECT_HOLDER, 200
    .equ    OBJECT_FLAGS, 256
    .equ    OBJECT_HAS_MODEL, 7
    .equ    OBJECT_LATE, 400        // what the end of a step reads
    .equ    HOLDER_MODEL, 40
    .equ    FAR, 24                 // places ahead: about one wait for memory
    .equ    NEAR, 8                 // places ahead: known to be used or not
    .equ    SMALL, 0x120
    .equ    SMALL_FAR, 32
// The work for helper threads (see parallel.inc)
    .equ    WORK_FUNCTION, 280      // then the list of items
    .equ    WORK_ITEMS, 300
    .equ    WORK_NEXT, 308

    .text
    .p2align 4

// Runs items of the work x0 until none is left, like the game's function, with
// two things more: each item gets its place in the list (x1) and the list's
// end (x2), so that it can look ahead, and while many items are left a thread
// takes up to eight at a time, which saves most of the traffic between the
// cores for the shared count.
    .global run_items
run_items:
    stp     x29, x30, [sp, #-48]!
    stp     x19, x20, [sp, #16]
    str     x21, [sp, #32]
    mov     x29, sp
    mov     x19, x0
1:
    ldr     w9, [x19, #WORK_ITEMS]
    add     x8, x19, #WORK_NEXT
    mov     w11, #8
2:
    ldaxr   w20, [x8]
    subs    w10, w9, w20
    b.le    5f
    lsr     w10, w10, #5
    cmp     w10, w11
    csel    w10, w10, w11, lo
    cmp     w10, #0
    csinc   w10, w10, wzr, ne
    add     w21, w20, w10
    stlxr   w12, w21, [x8]
    cbnz    w12, 2b
3:
    ldp     x9, x10, [x19, #WORK_FUNCTION]
    ldrsw   x2, [x19, #WORK_ITEMS]
    add     x1, x10, x20, lsl #3
    add     x2, x10, x2, lsl #3
    cbz     x9, 4f
    ldr     x0, [x1]
    blr     x9
4:
    add     w20, w20, #1
    cmp     w20, w21
    b.lt    3b
    b       1b
5:
    clrex
    ldr     x21, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #48
    ret

// The items of one pass are the objects with a model. x0 = the object, x1 and
// x2 from run_items. Four steps of the way to the model's data, each some
// objects ahead of the next.
    .global models_ahead
models_ahead:
    sub     x8, x2, x1
    cmp     x8, #8 * 12
    b.le    1f
    ldr     x9, [x1, #8 * 12]
    prfm    pldl2keep, [x9, #OBJECT_HOLDER - 8]
    prfm    pldl2keep, [x9, #OBJECT_FLAGS]
    prfm    pldl2keep, [x9, #OBJECT_LATE]
1:
    cmp     x8, #8 * 8
    b.le    2f
    ldr     x9, [x1, #8 * 8]
    ldr     x9, [x9, #OBJECT_HOLDER]
    prfm    pldl2keep, [x9, #HOLDER_MODEL]
2:
    cmp     x8, #8 * 5
    b.le    3f
    ldr     x9, [x1, #8 * 5]
    ldrb    w10, [x9, #OBJECT_FLAGS]
    tbz     w10, #OBJECT_HAS_MODEL, 3f
    ldr     x9, [x9, #OBJECT_HOLDER]
    cbz     x9, 3f
    ldr     x9, [x9, #HOLDER_MODEL]
    prfm    pldl2keep, [x9]
    prfm    pldl2keep, [x9, #64]
    prfm    pldl2keep, [x9, #168]
    prfm    pldl2keep, [x9, #328]
3:
    cmp     x8, #8 * 2
    b.le    4f
    ldr     x9, [x1, #8 * 2]
    ldrb    w10, [x9, #OBJECT_FLAGS]
    tbz     w10, #OBJECT_HAS_MODEL, 4f
    ldr     x9, [x9, #OBJECT_HOLDER]
    cbz     x9, 4f
    ldr     x9, [x9, #HOLDER_MODEL]
    cbz     x9, 4f
    ldr     x10, [x9, #64]
    ldp     x11, x12, [x9, #328]
    prfm    pldl2keep, [x10]
    prfm    pldl2keep, [x11, #40]
    prfm    pldl2keep, [x12, #136]
4:
    MODELS_PASS

// The head of a loop over places of the table: next place, end or not, in use
// or not. \place and \count are the loop's registers; the places in use go on
// at \used in the game's code. With \near also what the work for a place in use
// reads is fetched, some places ahead.
.macro PLACES name, place, count, used, end, near
    .global \name
\name:
0:
    add     \place, \place, #OBJECT
    prfm    pldl2keep, [\place, #FAR * OBJECT + OBJECT_KIND_LINE]
    subs    \count, \count, #1
    b.eq    1f
    .ifnb \near
    add     x9, \place, #NEAR * OBJECT
    ldrh    w10, [x9, #OBJECT_KIND]
    lsr     w10, w10, #4
    cmp     w10, #0x270
    csel    x9, x9, \place, ls
    ldr     x10, [x9, #OBJECT_HOLDER]
    prfm    pldl1keep, [x9, #64]
    prfm    pldl1keep, [x9, #OBJECT_FLAGS]
    prfm    pldl1keep, [x10, #HOLDER_MODEL]
    .endif
    ldrh    w8, [\place, #OBJECT_KIND]
    lsr     w8, w8, #4
    cmp     w8, #0x270
    b.hi    0b
    \used
1:
    \end
.endm

// The characters: a table of lists, one for each kind (0: none).
//   list    +0 its array, +8 and +10 how many of the two sorts it has
//   array   +0 the entries, +8 how many
//   entry   the character: +160 bit 0 active, +104 to +136 its parts
    .equ    PARTS, 104
    .equ    ACTIVE, 160
    .equ    FIRST_PART_DATA, 16

// Before the update of the list x0. x20 = its place in the table, x21 = bytes
// from there to the table's end. The next five lists, each one step further on
// the way to its first character than the one after it.
.macro NEXT_LIST reg
1:
    add     x10, x10, #8
    cmp     x10, x9
    b.hs    9f
    ldr     \reg, [x10]
    cbz     \reg, 1b
.endm
    .global lists_ahead
lists_ahead:
    add     x9, x20, x21
    mov     x10, x20
    NEXT_LIST x11
    ldr     w12, [x11, #8]
    ldr     x11, [x11]
    cbz     w12, 2f
    cbz     x11, 2f
    ldp     x11, x12, [x11]
    cbz     x12, 2f
    ldr     x11, [x11]
    cbz     x11, 2f
    ldp     x12, x13, [x11, #PARTS]
    prfm    pldl1keep, [x12, #FIRST_PART_DATA]
    prfm    pldl1keep, [x13]
2:
    NEXT_LIST x11
    ldr     x11, [x11]
    cbz     x11, 3f
    ldp     x11, x12, [x11]
    cbz     x12, 3f
    ldr     x11, [x11]
    prfm    pldl1keep, [x11]
    prfm    pldl1keep, [x11, #PARTS]
    prfm    pldl1keep, [x11, #ACTIVE]
3:
    NEXT_LIST x11
    ldr     x11, [x11]
    cbz     x11, 4f
    ldr     x11, [x11]
    prfm    pldl1keep, [x11]
4:
    NEXT_LIST x11
    ldr     x11, [x11]
    prfm    pldl1keep, [x11]
    NEXT_LIST x11
    prfm    pldl1keep, [x11]
9:
    LISTS_UPDATE

// The next character of a list: x8 = the entries, x9 = its number, x19 = the
// list, x27 = its number before the game checked it, w25 = characters left with
// this one. Gives x20 like the game.
    .global characters_ahead
characters_ahead:
    ldr     x20, [x8, x9, lsl #3]
    ldr     x10, [x19]
    ldr     x10, [x10, #8]
    add     x11, x27, #2
    cmp     x11, x10
    ccmp    w25, #2, #0, lo
    b.ls    1f
    ldr     x11, [x8, x11, lsl #3]
    prfm    pldl1keep, [x11]
    prfm    pldl1keep, [x11, #PARTS]
    prfm    pldl1keep, [x11, #ACTIVE]
1:
    add     x11, x27, #1
    cmp     x11, x10
    ccmp    w25, #1, #0, lo
    b.ls    2f
    ldr     x11, [x8, x11, lsl #3]
    cbz     x11, 2f
    ldp     x12, x13, [x11, #PARTS]
    prfm    pldl1keep, [x12, #FIRST_PART_DATA]
    prfm    pldl1keep, [x13]
2:
    cbz     x20, 3f
    ldrb    w9, [x20, #ACTIVE]
    tbz     w9, #0, 3f
    ldr     x9, [x20, #PARTS]
    cbz     x9, 3f
    ldr     x9, [x9, #FIRST_PART_DATA]
    prfm    pldl1keep, [x9]
3:
    CHARACTERS_NEXT

// Makes the list of free pieces of a new store: each piece gets the number of
// the next. x8 = the first, w3 = bytes of one, w4 = how many. The pieces are
// far apart: each is asked for eight steps before it is written.
    .global store_pieces
store_pieces:
    mov     w9, w3
    mov     w11, #1
1:
    prfm    pstl1keep, [x8, x9, lsl #3]
    str     w11, [x8]
    add     x8, x8, x9
    add     w11, w11, #1
    subs    w4, w4, #1
    b.ne    1b
    ret

// The area's list of objects (x22 = this entry, x25 -> its table): the next
// entry, then the call the game made here.
    .global entry_ahead
entry_ahead:
    ldr     w8, [x22]
    ldr     x9, [x25]
    add     x9, x9, w8, uxtw #4
    prfm    pldl1keep, [x9]
    ENTRY_CALL

// An object of a list of places: x20 = its number, x24 or x27 = the list.
.macro PLACED_AHEAD reg, list, number
    .global placed_ahead
placed_ahead:
    add     x8, \list, \number, lsl #3
    ldr     x9, [x8, #8 * 12]
    ldr     \reg, [x8]
    prfm    pldl1keep, [x9, #OBJECT_FLAGS]
    prfm    pldl1keep, [x9, #OBJECT_LATE]
    PLACED_NEXT
.endm

// The same for a loop over the second table of placed things (0x120 bytes
// each). \other: a second pointer that moves along, \kind: where a place says
// if it is in use (into \reg, up to \limit), \line and \line2: what is
// fetched ahead.
.macro SMALL_PLACES name, place, count, reg, kind, limit, line, line2, used, end, other
    .global \name
\name:
0:
    add     \place, \place, #SMALL
    .ifnb \other
    add     \other, \other, #SMALL
    .endif
    prfm    pldl2keep, [\place, #SMALL_FAR * SMALL + \line]
    .ifnb \line2
    prfm    pldl2keep, [\place, #SMALL_FAR * SMALL + \line2]
    .endif
    subs    \count, \count, #1
    b.eq    1f
    ldrh    \reg, [\place, #\kind]
    cmp     \reg, \limit
    b.hi    0b
    \used
1:
    \end
.endm
