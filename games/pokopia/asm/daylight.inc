// Pokopia: how much daylight reaches the cells under roofs and in caves. The
// game works this out for a piece of the world of 48 by 48 columns with 128
// cells each when it is loaded or changed: it collects the open edges of roofs,
// looks for the brightest one near every covered cell and packs the result.
//
// - edge_heights: the game looks for edges at every height from a column's top
//   to 127, on all four sides. There is none above the tallest of the four
//   neighbours, so the search ends there.
// - brightest: the search for the brightest edge passes over edges that are too
//   far away, 16 at a time. The game's own code does the rest for the others.
// - pack_1, pack_2: the result is packed 32 cells at a time, two in a byte.
//
// All three give the game's results to the bit. The file that includes this one
// defines where the game goes on: EDGES_SEARCH, EDGES_NEXT, BRIGHT_TRY,
// BRIGHT_NEXT, PACKED_1 and PACKED_2.

    .set    HEIGHTS, 0x48           // the columns' heights, in 4 KiB
    .set    SIDE, 48                // columns along each side, with the margin
    .set    MARGIN, 8
    .set    COLUMN, 128             // cells in a column
    .set    FIRST, 0xab80           // the first column that is packed: 7, 7
    .set    PACKED_SIDE, 34         // columns along each side that are packed
    .set    LAYER, PACKED_SIDE * PACKED_SIDE / 2

// x0, x8: the column, from -8; x9: 48; x12, x17: the four sides' steps along x0
// and x8; x19: the piece; x1: the first height. The heights end before x30,
// which the caller has saved.
    .global edge_heights
edge_heights:
    mov     w30, wzr
    mov     x3, xzr
1:  ldr     w7, [x12, x3]
    ldr     w6, [x17, x3]
    add     w7, w7, w0
    add     w6, w6, w8
    add     w7, w7, #MARGIN
    add     w6, w6, #MARGIN
    cmp     w7, #SIDE
    b.hs    2f                      // outside the piece
    cmp     w6, #SIDE
    b.hs    2f
    umaddl  x5, w6, w9, x19
    add     x5, x5, x7
    add     x5, x5, #HEIGHTS, lsl #12
    ldrb    w5, [x5]
    cmp     w5, w30
    csel    w30, w5, w30, hi
2:  add     x3, x3, #4
    cmp     x3, #16
    b.ne    1b
    mov     w5, #COLUMN
    cmp     w30, w5
    csel    w30, w30, w5, lo
    mov     x2, x1
    cmp     x1, x30
    b.hs    3f
    EDGES_SEARCH
3:  EDGES_NEXT

// x18: the edges of one part of the piece, 4 bytes each: place and light; x3:
// how many; x17: the next one; x1: the cell; s5: the best light so far, a whole
// number. An edge is worth a try when its light less the steps to it is more.
    .global brightest
brightest:
    fcvtzs  w4, s5
    ld3r    {v16.16b, v17.16b, v18.16b}, [x1]
    add     x19, x18, x17, lsl #2
    dup     v19.16b, w4
    movi    v20.16b, #127
1:  ld4     {v24.16b, v25.16b, v26.16b, v27.16b}, [x19], #64
    sabd    v24.16b, v24.16b, v16.16b
    sabd    v25.16b, v25.16b, v17.16b
    sabd    v26.16b, v26.16b, v18.16b
    and     v27.16b, v27.16b, v20.16b
    uqadd   v24.16b, v24.16b, v25.16b
    uqadd   v26.16b, v26.16b, v19.16b
    uqadd   v24.16b, v24.16b, v26.16b
    cmhi    v24.16b, v27.16b, v24.16b
    shrn    v24.8b, v24.8h, #4
    fmov    x4, d24
    cbnz    x4, 2f
    add     x17, x17, #16
    cmp     x17, x3
    b.lo    1b
    b       3f
2:  rbit    x4, x4
    clz     x4, x4
    add     x17, x17, x4, lsr #2
    cmp     x17, x3
    b.hs    3f                      // behind the last one
    add     x19, x18, x17, lsl #2
    BRIGHT_TRY
3:  fmov    s6, s5
    BRIGHT_NEXT

// x19: the piece; x21: where the result goes, behind two bytes. Two cells next
// to each other share a byte; 7 is full light, a solid cell becomes 15.
    .global pack_1, pack_2
pack_1:
    bl      pack
    PACKED_1
pack_2:
    bl      pack
    PACKED_2
pack:
    mov     w8, #FIRST
    add     x8, x19, x8
    add     x9, x21, #2
    movi    v4.16b, #7
    mov     w10, #PACKED_SIDE
    mov     w12, #LAYER
1:  mov     w11, #PACKED_SIDE / 2
2:  mov     x13, x9
    mov     w14, #COLUMN / 16
3:  ldr     q1, [x8, #COLUMN]
    ldr     q0, [x8], #16
    cmhi    v3.16b, v1.16b, v4.16b
    cmhi    v2.16b, v0.16b, v4.16b
    orr     v1.16b, v1.16b, v3.16b
    orr     v0.16b, v0.16b, v2.16b
    sli     v0.16b, v1.16b, #4
    .irp    n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    st1     {v0.b}[\n], [x13], x12
    .endr
    subs    w14, w14, #1
    b.ne    3b
    add     x8, x8, #COLUMN
    add     x9, x9, #1
    subs    w11, w11, #1
    b.ne    2b
    add     x8, x8, #(SIDE - PACKED_SIDE) * COLUMN
    subs    w10, w10, #1
    b.ne    1b
    ret
