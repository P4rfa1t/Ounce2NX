// Pokopia: the inner loops of the game's zlib. Areas are unpacked with it when
// they load, and saves are packed with it, on threads that share the cores
// with the frame. For the places see the file that includes this one.
//
// All give what the game's own loops give: the same bytes, the same matches
// (so the same packed data), the same checksum.
    .text

// --- unpacking ---------------------------------------------------------------
//
// inflate_fast(x0 = the stream, w1 = the room for output when inflate began).
// The game's loop takes two bytes of input at a time and decides before every
// symbol whether it needs more. Here eight bytes are taken at once, without a
// decision, and matches are copied 16 bytes at a time. Only the usual cases
// are handled here: symbols with enough input and room for output left, and
// matches in what this call wrote. At anything else (the end of a block, bad
// data, a match in the window, the last bytes) the symbol is left untouched
// and the game's function goes on from there.
//
// The stream:   +0 input  +8 its size  +24 output  +32 its room  +56 the state
// The state:    +80 bits taken from the input  +88 how many  +104, +112 the
//               tables for lengths and distances  +120, +124 their index bits
// A table entry: what it is (byte), the bits it takes (byte), a value (half)
    .equ    IN_ROOM, 16         // two times eight bytes, less one
    .equ    OUT_ROOM, 304       // two bytes, a match of 258 and what is
                                // written past its end: inside the room the
                                // caller names. One caller names up to twice
                                // the 16 KiB its buffer has, with the state
                                // behind it; the files with the places give
                                // it 16 KiB
// x2 input, x3 output, x4 bits, w5 how many, x6 and x7 the tables, x8 and x9
// their index masks, x10 and x11 the last input and output that will do, x1
// the first output, w12 the entry
.macro REFILL
    ldr     x13, [x2]
    ubfx    w14, w5, #3, #3
    lsl     x13, x13, x5
    sub     x2, x2, x14
    orr     x4, x4, x13
    add     x2, x2, #7
    orr     w5, w5, #56
.endm
// drops the bits of the entry
.macro TAKE_ENTRY
    ubfx    w13, w12, #8, #8
    lsr     x4, x4, x13
    sub     w5, w5, w13
.endm
// \to = the entry's value plus as many bits as its first byte says; x13 = how
// many those are
.macro VALUE to
    and     w13, w12, #15
    mov     \to, #-1
    lsl     \to, \to, w13
    bic     \to, w4, \to
    add     \to, \to, w12, lsr #16
.endm

    .p2align 4
    .global inflate_symbols
inflate_symbols:
    ldr     w13, [x0, #8]
    ldr     w14, [x0, #32]
    cmp     w13, #IN_ROOM
    b.lo    9f
    cmp     w14, #OUT_ROOM
    b.lo    9f
    ldr     x15, [x0, #56]
    ldr     x2, [x0]
    ldr     x3, [x0, #24]
    sub     w1, w1, w14
    ldr     x4, [x15, #80]
    ldr     w5, [x15, #88]
    ldp     x6, x7, [x15, #104]
    ldp     w8, w9, [x15, #120]
    add     x10, x2, x13
    add     x11, x3, x14
    sub     x10, x10, #IN_ROOM
    sub     x11, x11, #OUT_ROOM
    sub     x1, x3, x1
    mov     x13, #-1
    lsl     x8, x13, x8
    lsl     x9, x13, x9
    mvn     x8, x8
    mvn     x9, x9

    .p2align 4
1:
    cmp     x2, x10
    ccmp    x3, x11, #2, ls
    b.hi    8f
    REFILL
    // up to three single bytes
    .rept   3
    and     x13, x4, x8
    ldr     w12, [x6, x13, lsl #2]
    tst     w12, #0xff
    b.ne    2f
    TAKE_ENTRY
    lsr     w14, w12, #16
    strb    w14, [x3], #1
    .endr
    b       1b
2:
    REFILL
    mov     x15, x4                 // before the symbol
    mov     w16, w5
3:
    tbz     w12, #4, 6f
    TAKE_ENTRY
    VALUE   w17                     // the match's length
    lsr     x4, x4, x13
    sub     w5, w5, w13
    and     x13, x4, x9
    ldr     w12, [x7, x13, lsl #2]
4:
    TAKE_ENTRY
    tbz     w12, #4, 7f
    VALUE   w14                     // its distance
    lsr     x4, x4, x13
    sub     w5, w5, w13
    sub     x13, x3, x1
    cmp     x13, x14
    b.lo    75f                     // not written by this call
    sub     x13, x3, x14
    add     x12, x3, x17
    cmp     w14, #16
    b.lo    51f
5:
    ldr     q0, [x13], #16
    str     q0, [x3], #16
    cmp     x3, x12
    b.lo    5b
    mov     x3, x12
    b       1b
    // A distance below 16: what is written repeats itself. Each round doubles
    // what can be copied at once.
51:
    cmp     w14, #1
    b.eq    53f
52:
    ldr     q0, [x13]
    str     q0, [x3]
    add     x3, x3, x14
    lsl     w14, w14, #1
    cmp     w14, #16
    b.lo    52b
    cmp     x3, x12
    b.lo    5b
    mov     x3, x12
    b       1b
53:
    ld1r    {v0.16b}, [x13]
54:
    str     q0, [x3], #16
    cmp     x3, x12
    b.lo    54b
    mov     x3, x12
    b       1b

6:  // a length's code longer than the table's index: its second table
    tbnz    w12, #6, 75f            // the end of the block, or bad data
    TAKE_ENTRY
    VALUE   w14
    ldr     w12, [x6, x14, lsl #2]
    tst     w12, #0xff
    b.ne    3b
    TAKE_ENTRY
    lsr     w14, w12, #16
    strb    w14, [x3], #1
    b       1b
7:  // the same for a distance
    tbnz    w12, #6, 75f
    VALUE   w14
    ldr     w12, [x7, x14, lsl #2]
    b       4b
75:
    mov     x4, x15
    mov     w5, w16
8:  // whole bytes go back to the input
    lsr     w13, w5, #3
    and     w5, w5, #7
    sub     x2, x2, x13
    mov     x14, #-1
    lsl     x14, x14, x5
    bic     x4, x4, x14
    ldr     x15, [x0, #56]
    sub     x13, x10, x2
    sub     x14, x11, x3
    sub     x1, x3, x1
    add     w13, w13, #IN_ROOM
    add     w14, w14, #OUT_ROOM
    add     w1, w1, w14
    str     x4, [x15, #80]
    str     w5, [x15, #88]
    str     x2, [x0]
    str     w13, [x0, #8]
    str     x3, [x0, #24]
    str     w14, [x0, #32]
    // The game's function asks for 258 bytes of room, and for 6 of input: there
    // are more, a round takes at most 68 of 128 bits.
    cmp     w14, #258
    b.lo    10f
9:
    GAME_INFLATE
10:
    ret

// --- the checksum --------------------------------------------------------------
//
// adler32(x0 = the sum so far, x1 = the data, x2 = its size): two sums, of the
// bytes and of the first sum after each byte, both modulo 65521. The game adds
// byte by byte; here 32 at a time.
    .equ    ADLER, 65521
    .equ    ADLER_ROUNDS, 173       // of 32 bytes: then the sums may be full
    .p2align 4
    .global adler
adler:
    cmp     x2, #64
    ccmp    x1, #0, #4, hs
    b.eq    9f
    and     w8, w0, #0xffff
    lsr     w9, w0, #16
    adr     x10, 8f
    mov     w14, #ADLER
    ld1     {v24.16b, v25.16b}, [x10]
    uxtl2   v27.8h, v25.16b
    uxtl    v26.8h, v25.8b
    uxtl2   v25.8h, v24.16b
    uxtl    v24.8h, v24.8b          // 32 .. 1
1:
    lsr     x10, x2, #5
    mov     w11, #ADLER_ROUNDS
    cmp     x10, x11
    csel    x10, x10, x11, lo
    sub     x2, x2, x10, lsl #5
    lsl     w12, w10, #5
    madd    w9, w8, w12, w9         // the first sum before, once a byte
    movi    v0.2d, #0               // the bytes' sum
    movi    v1.2d, #0               // it before each 32 bytes, added up
    movi    v2.2d, #0               // the sum of every 32nd byte
    movi    v3.2d, #0
    movi    v4.2d, #0
    movi    v5.2d, #0
2:
    ldp     q6, q7, [x1], #32
    add     v1.4s, v1.4s, v0.4s
    uaddlp  v16.8h, v6.16b
    uaddw   v2.8h, v2.8h, v6.8b
    uaddw2  v3.8h, v3.8h, v6.16b
    uadalp  v16.8h, v7.16b
    uaddw   v4.8h, v4.8h, v7.8b
    uaddw2  v5.8h, v5.8h, v7.16b
    subs    x10, x10, #1
    uadalp  v0.4s, v16.8h
    b.ne    2b
    shl     v1.4s, v1.4s, #5
    umlal   v1.4s, v2.4h, v24.4h
    umlal2  v1.4s, v2.8h, v24.8h
    umlal   v1.4s, v3.4h, v25.4h
    umlal2  v1.4s, v3.8h, v25.8h
    umlal   v1.4s, v4.4h, v26.4h
    umlal2  v1.4s, v4.8h, v26.8h
    umlal   v1.4s, v5.4h, v27.4h
    umlal2  v1.4s, v5.8h, v27.8h
    addv    s0, v0.4s
    addv    s1, v1.4s
    fmov    w10, s0
    fmov    w11, s1
    add     w8, w8, w10
    add     w9, w9, w11
    udiv    w10, w8, w14
    udiv    w11, w9, w14
    msub    w8, w10, w14, w8
    msub    w9, w11, w14, w9
    cmp     x2, #32
    b.hs    1b
    cbz     x2, 4f
3:
    ldrb    w10, [x1], #1
    subs    x2, x2, #1
    add     w8, w8, w10
    add     w9, w9, w8
    b.ne    3b
    udiv    w10, w8, w14
    udiv    w11, w9, w14
    msub    w8, w10, w14, w8
    msub    w9, w11, w14, w9
4:
    orr     w0, w8, w9, lsl #16
    ret
9:
    GAME_ADLER
    .p2align 4
8:
    .byte   32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17
    .byte   16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1

// --- packing -----------------------------------------------------------------
//
// longest_match(x0 = the packer's state, w1 = the first place to look at): the
// longest of the earlier places that begin like the current one. The game
// compares byte by byte, here a place is looked at with two compares and then
// eight bytes at a time.
//
// The state: +80 the window's size  +88 its mask  +96 the window  +112 for
// each place the one before it  +172 the current place  +176 the match found
// +180 bytes left  +184 the length to beat  +188 places to look at at most
// +204 a length that will do for a shorter search  +208 one that will do
    .equ    MAX_MATCH, 258
    .p2align 4
    .global longest_match
longest_match:
    ldr     x4, [x0, #96]
    ldr     w13, [x0, #172]
    ldr     w14, [x0, #80]
    ldp     w2, w8, [x0, #184]
    ldp     w15, w9, [x0, #204]
    ldr     w10, [x0, #180]
    ldr     x5, [x0, #112]
    ldr     w6, [x0, #88]
    add     x3, x4, x13
    sub     w14, w14, #MAX_MATCH + 4
    subs    w7, w13, w14            // no match may lie further back
    csel    w7, wzr, w7, lo
    cmp     w2, w15
    lsr     w15, w8, #2
    csel    w8, w8, w15, lo
    cmp     w9, w10
    csel    w9, w9, w10, lo
    add     x13, x3, w2, sxtw
    ldrh    w12, [x3]
    ldurh   w11, [x13, #-1]         // the bytes a longer match ends with
1:
    add     x13, x4, w1, uxtw
    add     x14, x13, w2, sxtw
    ldurh   w14, [x14, #-1]
    cmp     w14, w11
    b.ne    3f
    ldrh    w14, [x13]
    cmp     w14, w12
    b.ne    3f
    mov     x15, #2
2:
    ldr     x16, [x3, x15]
    ldr     x17, [x13, x15]
    eor     x16, x16, x17
    cbnz    x16, 5f
    add     x15, x15, #8
    cmp     x15, #MAX_MATCH
    b.lo    2b
    b       6f
3:
    and     w14, w1, w6
    ldrh    w1, [x5, x14, lsl #1]
    cmp     w7, w1
    b.hs    4f
    subs    w8, w8, #1
    b.ne    1b
4:
    cmp     w2, w10
    csel    w0, w2, w10, lo
    ret
5:
    rbit    x16, x16
    clz     x16, x16
    add     x15, x15, x16, lsr #3
6:
    cmp     w15, w2
    b.le    3b
    str     w1, [x0, #176]
    mov     w2, w15
    cmp     w2, w9
    b.ge    4b
    add     x13, x3, x2
    ldurh   w11, [x13, #-1]
    b       3b

// The packer's window moves on by its size w every so often, and so do the
// places in its two tables: each less w, or 0. The game works out the vector
// of w anew for every 16 places. x13 = 16 bytes before the end of the table,
// x14 = how many places, v1 = w in each word, v5 = the most a place can be.
.macro TABLE_ON
    umin    v2.4s, v1.4s, v5.4s
    uzp1    v2.8h, v2.8h, v2.8h
1:
    ldp     q4, q3, [x13, #-16]
    subs    x14, x14, #16
    uqsub   v3.8h, v3.8h, v2.8h
    uqsub   v4.8h, v4.8h, v2.8h
    stp     q4, q3, [x13, #-16]
    sub     x13, x13, #32
    b.ne    1b
.endm
    .p2align 4
    .global table_on_1, table_on_2
table_on_1:
    TABLE_ON
    GAME_TABLE_1
    .p2align 4
table_on_2:
    TABLE_ON
    GAME_TABLE_2
