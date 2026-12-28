// Pokopia's sound decoder: the last step of a block of 512 samples, for the
// versions' 81-sound-decoder.s. It turns the block's 512 values into 1024
// samples (an inverse modified cosine transform, as a complex transform of
// 256 points with a turn before and after), weights them with the window,
// adds the first half to what the last block left and keeps the second.
//
// The game does this one number at a time, in passes that jump through the
// data. This code does four at a time: the first passes run on the four
// quarters of the points, one in each lane, the later ones on neighbours.
// Every number is computed by the same operations in the same order as in the
// game, with its fused multiply-adds, so the sound is the same to the bit.
//
// The including file defines IMDCT_DONE, the branch back into the game. Uses
// x0..x18, v0..v7 and v16..v31, no stack.

    .text
    .global imdct

// Reverses the four numbers of \s into \d.
.macro REV d, s
    rev64   \d\().4s, \s\().4s
    ext     \d\().16b, \d\().16b, \d\().16b, #8
.endm

// The sums and differences every butterfly starts with, on the points
// r0/i0..r3/i3. Leaves the new points 0 and 2 in place and
//   \r1 = A - D    \i1 = B + C    \t0 = A + D    \t1 = B - C
// with A = r0 - r1, B = i0 - i1, C = r3 - r2, D = i3 - i2 (old values).
.macro CROSS r0, i0, r1, i1, r2, i2, r3, i3, t0, t1, t2, t3
    fsub    \t0\().4s, \r0\().4s, \r1\().4s
    fadd    \r0\().4s, \r0\().4s, \r1\().4s
    fsub    \t1\().4s, \i0\().4s, \i1\().4s
    fadd    \i0\().4s, \i1\().4s, \i0\().4s
    fsub    \t2\().4s, \r3\().4s, \r2\().4s
    fadd    \r2\().4s, \r3\().4s, \r2\().4s
    fsub    \t3\().4s, \i3\().4s, \i2\().4s
    fadd    \i2\().4s, \i3\().4s, \i2\().4s
    fsub    \r1\().4s, \t0\().4s, \t3\().4s
    fadd    \t0\().4s, \t0\().4s, \t3\().4s
    fadd    \i1\().4s, \t1\().4s, \t2\().4s
    fsub    \t1\().4s, \t1\().4s, \t2\().4s
.endm

// CROSS, then the points 1 and 3 turned by the factors c1/s1 and c3/s3.
// Leaves point 1 in \t2/\t3, the others in place.
.macro TURN r0, i0, r1, i1, r2, i2, r3, i3, t0, t1, t2, t3, c1, s1, c3, s3
    CROSS   \r0, \i0, \r1, \i1, \r2, \i2, \r3, \i3, \t0, \t1, \t2, \t3
    fmul    \t2\().4s, \s1\().4s, \i1\().4s
    fmul    \t3\().4s, \s1\().4s, \r1\().4s
    fmul    \r3\().4s, \s3\().4s, \t1\().4s
    fmul    \i3\().4s, \s3\().4s, \t0\().4s
    fneg    \t3\().4s, \t3\().4s
    fneg    \i3\().4s, \i3\().4s
    fmla    \t2\().4s, \c1\().4s, \r1\().4s
    fmla    \t3\().4s, \c1\().4s, \i1\().4s
    fmla    \r3\().4s, \c3\().4s, \t0\().4s
    fmla    \i3\().4s, \c3\().4s, \t1\().4s
.endm

// The first lane after TURN in a pass's second block: the game turns it by
// 45 degrees in another order of operations. \c1's first lane is cos 45.
.macro LANE45 r1, i1, r3, i3, t0, t1, t2, t3, c1, x, y
    fadd    s\x, s\i1, s\r1
    fsub    s\y, s\i1, s\r1
    fmul    s\x, s\x, s\c1
    fmul    s\y, s\y, s\c1
    ins     v\t2\().s[0], v\x\().s[0]
    ins     v\t3\().s[0], v\y\().s[0]
    fsub    s\x, s\t1, s\t0
    fadd    s\y, s\t1, s\t0
    fmul    s\x, s\x, s\c1
    fnmul   s\y, s\y, s\c1
    ins     v\r3\().s[0], v\x\().s[0]
    ins     v\i3\().s[0], v\y\().s[0]
.endm

// CROSS, then the points 1 and 3 turned by the first lanes of c1/s1, c3/s3.
.macro TURNS r0, i0, r1, i1, r2, i2, r3, i3, t0, t1, t2, t3, c1, s1, c3, s3
    CROSS   \r0, \i0, \r1, \i1, \r2, \i2, \r3, \i3, \t0, \t1, \t2, \t3
    fmul    \t2\().4s, \i1\().4s, \s1\().s[0]
    fmul    \t3\().4s, \r1\().4s, \s1\().s[0]
    fmul    \r3\().4s, \t1\().4s, \s3\().s[0]
    fmul    \i3\().4s, \t0\().4s, \s3\().s[0]
    fneg    \t3\().4s, \t3\().4s
    fneg    \i3\().4s, \i3\().4s
    fmla    \t2\().4s, \r1\().4s, \c1\().s[0]
    fmla    \t3\().4s, \i1\().4s, \c1\().s[0]
    fmla    \r3\().4s, \t0\().4s, \c3\().s[0]
    fmla    \i3\().4s, \t1\().4s, \c3\().s[0]
.endm

// CROSS, then the points 1 and 3 turned by 45 and 135 degrees. \c: cos 45.
.macro TURN45 r0, i0, r1, i1, r2, i2, r3, i3, t0, t1, t2, t3, c
    CROSS   \r0, \i0, \r1, \i1, \r2, \i2, \r3, \i3, \t0, \t1, \t2, \t3
    fadd    \t2\().4s, \i1\().4s, \r1\().4s
    fsub    \t3\().4s, \i1\().4s, \r1\().4s
    fsub    \r3\().4s, \t1\().4s, \t0\().4s
    fadd    \i3\().4s, \t1\().4s, \t0\().4s
    fmul    \t2\().4s, \t2\().4s, \c\().s[0]
    fmul    \t3\().4s, \t3\().4s, \c\().s[0]
    fmul    \r3\().4s, \r3\().4s, \c\().s[0]
    fmul    \i3\().4s, \i3\().4s, \c\().s[0]
    fneg    \i3\().4s, \i3\().4s
.endm

// Loads and stores the points at x9..x12 + \at. PUT writes all four lanes,
// PUT013 the lanes 0, 1 and 3, PUT2 only lane 2 (x13 = 8, x14 = 24 and
// \at = 0 for the last two, which move the pointers).
.macro GET at
    ldp     q0, q1, [x9, #\at]
    ldp     q2, q3, [x10, #\at]
    ldp     q4, q5, [x11, #\at]
    ldp     q6, q7, [x12, #\at]
.endm
.macro PUT at, r0, i0, r1, i1, r2, i2, r3, i3
    stp     q\r0, q\i0, [x9, #\at]
    stp     q\r1, q\i1, [x10, #\at]
    stp     q\r2, q\i2, [x11, #\at]
    stp     q\r3, q\i3, [x12, #\at]
.endm
.macro PUT1 how, at, base, r, i
    add     x15, \base, #\at + 8
    add     x16, \base, #\at + 24
.ifc \how, 013
    str     d\r, [x15, #-8]
    str     d\i, [x16, #-8]
    add     x15, x15, #4
    add     x16, x16, #4
    st1     {v\r\().s}[3], [x15]
    st1     {v\i\().s}[3], [x16]
.else
    st1     {v\r\().s}[2], [x15]
    st1     {v\i\().s}[2], [x16]
.endif
.endm
.macro PUT013 at, r0, i0, r1, i1, r2, i2, r3, i3
    PUT1    013, \at, x9, \r0, \i0
    PUT1    013, \at, x10, \r1, \i1
    PUT1    013, \at, x11, \r2, \i2
    PUT1    013, \at, x12, \r3, \i3
.endm
.macro PUT2 at, r0, i0, r1, i1, r2, i2, r3, i3
    PUT1    2, \at, x9, \r0, \i0
    PUT1    2, \at, x10, \r1, \i1
    PUT1    2, \at, x11, \r2, \i2
    PUT1    2, \at, x12, \r3, \i3
.endm

// One chunk of the pass of 64 points in the four quarters.
.macro CHUNK64 put
    GET     0
    CROSS   v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23
    \put    0, 0, 1, 2, 3, 4, 5, 20, 21
    GET     32
    TURN45  v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v30
    \put    32, 0, 1, 22, 23, 4, 5, 6, 7
    GET     64
    TURNS   v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v24, v25, v26, v27
    \put    64, 0, 1, 22, 23, 4, 5, 6, 7
    GET     96
    TURNS   v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v26, v27, v28, v29
    \put    96, 0, 1, 22, 23, 4, 5, 6, 7
.endm

// One chunk of the pass of 128 points in the two halves.
.macro CHUNK128 put
    GET     0
    CROSS   v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23
    \put    0, 0, 1, 2, 3, 4, 5, 20, 21
    GET     64
    TURN45  v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v30
    \put    64, 0, 1, 22, 23, 4, 5, 6, 7
.endm
// In place of the call of the transform and the window loop after it. x1 the
// 512 values, x3 the game's tables, x4 its work area, x19 the window, x22 how
// many channels the output has, x25 the output, x26 the second half of the
// last block.
    .p2align 4
imdct:
    // 1. Turn the values and store them in the order the passes need: value
    // vector n goes to slot rev(n), and the four lanes are the four quarters
    // 0, 2, 1, 3 of the 256 points.
    add     x5, x3, #0x800
    add     x9, x3, #0xbf0
    mov     x6, x1
    add     x7, x1, #0x7e0
    add     x13, x4, #0x7e0
    mov     w8, wzr
    mov     x14, #-32
.Lin:
    ld2     {v0.4s, v1.4s}, [x6], #32
    ld2     {v2.4s, v3.4s}, [x7], x14
    ldr     q4, [x5, #0x400]
    ldr     q5, [x5], #16
    ldr     q6, [x9, #0x400]
    ldr     q7, [x9], #-16
    REV     v3, v3
    REV     v1, v1
    fmul    v16.4s, v3.4s, v4.4s
    fmul    v17.4s, v3.4s, v5.4s
    fmul    v18.4s, v1.4s, v6.4s
    fmul    v19.4s, v1.4s, v7.4s
    fneg    v16.4s, v16.4s
    fneg    v18.4s, v18.4s
    fmla    v16.4s, v0.4s, v5.4s
    fmla    v17.4s, v0.4s, v4.4s
    fmla    v18.4s, v2.4s, v7.4s
    fmla    v19.4s, v2.4s, v6.4s
    rbit    w10, w8
    add     w8, w8, #1
    lsr     w10, w10, #21
    add     x11, x4, x10
    sub     x12, x13, x10
    stp     q16, q17, [x11]
    stp     q18, q19, [x12]
    cmp     w8, #32
    b.ne    .Lin

    // 2. The passes of 4 and of 8 points, on 8 slots at a time.
    adr     x5, .Ltable
    mov     x9, x4
    mov     w8, wzr
.Lsmall:
    ldp     q0, q1, [x9]
    ldp     q2, q3, [x9, #32]
    ldp     q4, q5, [x9, #64]
    ldp     q6, q7, [x9, #96]
    ldp     q16, q17, [x5], #32
    ldp     q18, q19, [x5], #32
    TURN    v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v16, v17, v18, v19
    stp     q22, q23, [x9, #32]
    stp     q6, q7, [x9, #96]
    ldp     q24, q25, [x9, #128]
    ldp     q26, q27, [x9, #160]
    ldp     q28, q29, [x9, #192]
    ldp     q30, q31, [x9, #224]
    ldp     q16, q17, [x5], #32
    ldp     q18, q19, [x5], #32
    TURN    v24, v25, v26, v27, v28, v29, v30, v31, v20, v21, v22, v23, v16, v17, v18, v19
    cbnz    w8, 1f
    LANE45  26, 27, 30, 31, 20, 21, 22, 23, 16, 2, 3
1:  stp     q22, q23, [x9, #160]
    stp     q30, q31, [x9, #224]
    ldp     q16, q17, [x5], #32
    ldp     q18, q19, [x5], #32
    TURN    v0, v1, v4, v5, v24, v25, v28, v29, v20, v21, v22, v23, v16, v17, v18, v19
    cmp     w8, #1
    b.ne    2f
    LANE45  4, 5, 28, 29, 20, 21, 22, 23, 16, 2, 3
2:  stp     q0, q1, [x9]
    stp     q22, q23, [x9, #64]
    stp     q24, q25, [x9, #128]
    stp     q28, q29, [x9, #192]
    add     x9, x9, #256
    add     w8, w8, #1
    cmp     w8, #8
    b.ne    .Lsmall

    // 3. The passes of 16 and of 32 points. x7 is a quarter of a block in
    // bytes; a block turns the slots [0, 1/2) and [3/4, 7/8) of a quarter.
    mov     x7, #128
.Lpass:
    mov     x9, x4
    mov     w8, wzr
.Lblock:
    ldp     q16, q17, [x5], #32
    ldp     q18, q19, [x5], #32
    lsr     w13, w7, #6
    mov     w14, wzr
.Lrange:
    add     x10, x9, x7
    add     x11, x10, x7
    add     x12, x11, x7
.Lslot:
    ldp     q0, q1, [x9], #32
    ldp     q2, q3, [x10], #32
    ldp     q4, q5, [x11], #32
    ldp     q6, q7, [x12], #32
    TURN    v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23, v16, v17, v18, v19
    cmp     w8, #1
    b.ne    3f
    LANE45  2, 3, 6, 7, 20, 21, 22, 23, 16, 24, 25
3:  stp     q0, q1, [x9, #-32]
    stp     q22, q23, [x10, #-32]
    stp     q4, q5, [x11, #-32]
    stp     q6, q7, [x12, #-32]
    subs    w13, w13, #1
    b.ne    .Lslot
    add     x9, x9, x7, lsr #2
    mov     w13, #1
    eor     w14, w14, #1
    cbnz    w14, .Lrange
    // x9 is 7/8 + 1/4 of a quarter past the block's start (at 4 slots 1 + 1/4)
    add     w8, w8, #1
    madd    x9, x8, x7, xzr
    add     x9, x4, x9, lsl #2
    sub     x10, x9, x4
    cmp     x10, #0x800
    b.ne    .Lblock
    lsl     x7, x7, #1
    cmp     x7, #256
    b.eq    .Lpass

    // 4. Give each quarter its own vectors: chunk t (points 4t..4t+3) of the
    // quarters 0..3 then lies at t * 128 + 0, 32, 64, 96.
    mov     x9, x4
    mov     w8, #16
.Lquarters:
    ldp     q0, q1, [x9]
    ldp     q2, q3, [x9, #32]
    ldp     q4, q5, [x9, #64]
    ldp     q6, q7, [x9, #96]
    trn1    v16.4s, v0.4s, v2.4s
    trn2    v17.4s, v0.4s, v2.4s
    trn1    v18.4s, v4.4s, v6.4s
    trn2    v19.4s, v4.4s, v6.4s
    trn1    v20.4s, v1.4s, v3.4s
    trn2    v21.4s, v1.4s, v3.4s
    trn1    v22.4s, v5.4s, v7.4s
    trn2    v23.4s, v5.4s, v7.4s
    trn1    v0.2d, v16.2d, v18.2d
    trn2    v2.2d, v16.2d, v18.2d
    trn1    v4.2d, v17.2d, v19.2d
    trn2    v6.2d, v17.2d, v19.2d
    trn1    v1.2d, v20.2d, v22.2d
    trn2    v3.2d, v20.2d, v22.2d
    trn1    v5.2d, v21.2d, v23.2d
    trn2    v7.2d, v21.2d, v23.2d
    stp     q0, q1, [x9]
    stp     q2, q3, [x9, #32]
    stp     q4, q5, [x9, #64]
    stp     q6, q7, [x9, #96]
    add     x9, x9, #128
    subs    w8, w8, #1
    b.ne    .Lquarters

    // 5. The pass of 64 points: chunks 0 and 1 and the points 0, 1, 3 of
    // chunk 3, each quarter with its own factors.
    ldr     s24, [x3, #64]              // cos and sin of 16, 48, 144 / 256
    ldr     s25, [x3, #1088]
    ldr     s26, [x3, #192]
    ldr     s27, [x3, #1216]
    ldr     s28, [x3, #576]
    ldr     s29, [x3, #1600]
    ldr     s30, [x3, #128]             // cos 45
    mov     x9, x4
    add     x10, x4, #512
    add     x11, x4, #1024
    add     x12, x4, #1536
    mov     w8, #2
.Lp64:
    CHUNK64 PUT
    add     x9, x9, #128
    add     x10, x10, #128
    add     x11, x11, #128
    add     x12, x12, #128
    subs    w8, w8, #1
    b.ne    .Lp64
    add     x9, x9, #128
    add     x10, x10, #128
    add     x11, x11, #128
    add     x12, x12, #128
    CHUNK64 PUT013

    // 6. The pass of 128 points: chunks 0..3 and 6 and point 2 of chunk 7.
    mov     x9, x4
    add     x10, x4, #1024
    add     x11, x4, #32
    add     x12, x10, #32
    mov     w8, #5
.Lp128:
    CHUNK128 PUT
    mov     w13, #128
    mov     w14, #384
    subs    w8, w8, #1
    cmp     w8, #1
    csel    w13, w14, w13, eq
    add     x9, x9, x13
    add     x10, x10, x13
    add     x11, x11, x13
    add     x12, x12, x13
    cbnz    w8, .Lp128
    CHUNK128 PUT2

    // 7. The pass of 256 points (chunks 0..7, 12, 13, points 0, 1, 3 of 15)
    // and the last pass, on halves. The points go to x1, in order.
    mov     x9, x4
    mov     x10, x1
    add     x11, x1, #0x400
    mov     w8, #0x4f00                 // the chunks with only the last pass
    mov     w12, #16
.Llast:
    ldp     q0, q1, [x9], #32
    ldp     q2, q3, [x9], #32
    ldp     q4, q5, [x9], #32
    ldp     q6, q7, [x9], #32
    tbnz    w8, #0, .Lhalves
    cmp     w12, #1
    b.ne    4f
    // points of the last pass for lane 2 of chunk 15
    fadd    v24.4s, v2.4s, v6.4s
    fadd    v25.4s, v7.4s, v3.4s
    fsub    v26.4s, v2.4s, v6.4s
    fsub    v27.4s, v3.4s, v7.4s
    mov     v28.16b, v0.16b
    mov     v29.16b, v1.16b
    mov     v30.16b, v4.16b
    mov     v31.16b, v5.16b
4:  CROSS   v0, v1, v2, v3, v4, v5, v6, v7, v20, v21, v22, v23
    cmp     w12, #1
    b.ne    5f
    ins     v0.s[2], v28.s[2]
    ins     v1.s[2], v29.s[2]
    ins     v4.s[2], v30.s[2]
    ins     v5.s[2], v31.s[2]
    ins     v2.s[2], v24.s[2]
    ins     v3.s[2], v25.s[2]
    ins     v20.s[2], v26.s[2]
    ins     v21.s[2], v27.s[2]
5:  fadd    v16.4s, v0.4s, v4.4s
    fadd    v17.4s, v5.4s, v1.4s
    fsub    v18.4s, v0.4s, v4.4s
    fsub    v19.4s, v1.4s, v5.4s
    stp     q2, q3, [x10, #0x200]
    stp     q20, q21, [x11, #0x200]
    stp     q16, q17, [x10], #32
    stp     q18, q19, [x11], #32
    lsr     w8, w8, #1
    subs    w12, w12, #1
    b.ne    .Llast
    b       .Lout
.Lhalves:
    fadd    v16.4s, v0.4s, v4.4s
    fadd    v17.4s, v5.4s, v1.4s
    fsub    v18.4s, v0.4s, v4.4s
    fsub    v19.4s, v1.4s, v5.4s
    fadd    v20.4s, v2.4s, v6.4s
    fadd    v21.4s, v7.4s, v3.4s
    fsub    v22.4s, v2.4s, v6.4s
    fsub    v23.4s, v3.4s, v7.4s
    stp     q20, q21, [x10, #0x200]
    stp     q22, q23, [x11, #0x200]
    stp     q16, q17, [x10], #32
    stp     q18, q19, [x11], #32
    lsr     w8, w8, #1
    subs    w12, w12, #1
    b.ne    .Llast

    // 8. Turn the points again and add them, through the window, to the
    // second half of the last block. Point vector n and its mirror 63 - n
    // give 16 output values around the middle and 16 values of the second
    // half, which is kept for the next block.
.Lout:
    add     x5, x3, #0x800              // factors, upwards and downwards
    add     x6, x3, #0xbf0
    mov     x9, x1                      // points, upwards and downwards
    add     x10, x1, #0x7e0
    add     x11, x19, #0x400            // window
    add     x12, x19, #0x3e0
    add     x13, x26, #0x400            // the last block's half
    add     x14, x26, #0x3e0
    mov     x3, x13                     // and in its place the kept one
    mov     x4, x14
    lsl     x7, x22, #2                 // from one output value to the next
    lsl     x8, x22, #3
    add     x15, x25, x22, lsl #10      // output: even and odd, upwards
    add     x16, x15, x7
    sub     x17, x15, x22, lsl #5       // and the 8 values before them
    add     x18, x17, x7
    mov     w0, #0x3b000000             // 2 / 1024
    fmov    s31, w0
    mov     x2, #-32
    mov     w0, #32
.Lwin:
    ldp     q0, q1, [x9], #32
    ldp     q2, q3, [x10], #-32
    ldr     q5, [x5, #0x400]
    ldr     q4, [x5], #16
    ldr     q7, [x6, #0x400]
    ldr     q6, [x6], #-16
    fmul    v16.4s, v1.4s, v5.4s
    fmul    v17.4s, v1.4s, v4.4s
    fmul    v18.4s, v3.4s, v7.4s
    fmul    v19.4s, v3.4s, v6.4s
    fmls    v16.4s, v0.4s, v4.4s        // -re of n
    fmla    v17.4s, v0.4s, v5.4s        // im of n
    fmls    v18.4s, v2.4s, v6.4s        // -re of the mirror
    fmla    v19.4s, v2.4s, v7.4s        // im of the mirror
    ld2     {v20.4s, v21.4s}, [x11], #32
    ld2     {v22.4s, v23.4s}, [x12], x2
    ld2     {v24.4s, v25.4s}, [x13], #32
    ld2     {v26.4s, v27.4s}, [x14], x2
    fmul    v16.4s, v16.4s, v31.s[0]
    fmul    v17.4s, v17.4s, v31.s[0]
    fmul    v18.4s, v18.4s, v31.s[0]
    fmul    v19.4s, v19.4s, v31.s[0]
    REV     v0, v17
    REV     v1, v18
    REV     v2, v23
    REV     v3, v21
    // the output: upwards from the middle, then downwards
    fmul    v4.4s, v17.4s, v20.4s
    fmul    v5.4s, v1.4s, v21.4s
    fmul    v6.4s, v18.4s, v22.4s
    fmul    v7.4s, v0.4s, v23.4s
    fadd    v4.4s, v4.4s, v24.4s
    fadd    v5.4s, v5.4s, v25.4s
    fsub    v6.4s, v26.4s, v6.4s
    fsub    v7.4s, v27.4s, v7.4s
    // the kept half
    fmul    v28.4s, v16.4s, v2.4s
    fmul    v29.4s, v19.4s, v22.4s
    fmul    v26.4s, v19.4s, v3.4s
    fmul    v27.4s, v16.4s, v20.4s
    REV     v29, v29
    REV     v27, v27
    st2     {v28.4s, v29.4s}, [x3], #32
    st2     {v26.4s, v27.4s}, [x4], x2
    cmp     w22, #1
    b.ne    6f
    st2     {v4.4s, v5.4s}, [x15], #32
    st2     {v6.4s, v7.4s}, [x17], x2
    subs    w0, w0, #1
    b.ne    .Lwin
    b       .Lend
6:
    .irp    l, 0, 1, 2, 3
    st1     {v4.s}[\l], [x15], x8
    st1     {v5.s}[\l], [x16], x8
    st1     {v6.s}[\l], [x17], x8
    st1     {v7.s}[\l], [x18], x8
    .endr
    sub     x17, x17, x22, lsl #6
    sub     x18, x18, x22, lsl #6
    subs    w0, w0, #1
    b.ne    .Lwin
.Lend:
    IMDCT_DONE

    .p2align 4
.Ltable:
    // m = 4, block 0
    .single 1.0, 0.9996988, 0.99879545, 0.99729043
    .single 0.0, 0.024541229, 0.049067676, 0.07356457
    .single 1.0, 0.99729043, 0.9891765, 0.9757021
    .single 0.0, 0.07356457, 0.14673047, 0.21910124
    // m = 4, block 1
    .single 0.70710677, 0.6895405, 0.6715589, 0.6531728
    .single 0.70710677, 0.7242471, 0.7409512, 0.7572089
    .single -0.70710677, -0.7572088, -0.80320764, -0.84485364
    .single 0.70710677, 0.65317285, 0.59569913, 0.53499746
    // m = 8, block 0
    .single 1.0, 0.99879545, 0.9951847, 0.9891765
    .single 0.0, 0.049067676, 0.09801714, 0.14673047
    .single 1.0, 0.9891765, 0.95694035, 0.9039893
    .single 0.0, 0.14673047, 0.29028466, 0.42755508
    // m = 4, block 2
    .single 0.9238795, 0.9142097, 0.9039893, 0.8932243
    .single 0.38268346, 0.40524134, 0.42755508, 0.44961134
    .single 0.38268343, 0.31368166, 0.24298012, 0.17096186
    .single 0.9238795, 0.9495282, 0.97003126, 0.98527765
    // m = 4, block 3
    .single 0.38268343, 0.35989496, 0.33688983, 0.31368166
    .single 0.9238795, 0.9329928, 0.94154406, 0.9495282
    .single -0.9238795, -0.8932242, -0.85772854, -0.8175847
    .single -0.38268343, -0.4496115, -0.5141029, -0.57580835
    // m = 8, block 1
    .single 0.70710677, 0.6715589, 0.6343933, 0.5956993
    .single 0.70710677, 0.7409512, 0.77301043, 0.8032075
    .single -0.70710677, -0.80320764, -0.88192135, -0.9415441
    .single 0.70710677, 0.59569913, 0.47139663, 0.3368898
    // m = 4, block 4
    .single 0.98078525, 0.9757021, 0.97003126, 0.96377605
    .single 0.19509032, 0.21910124, 0.2429802, 0.26671278
    .single 0.8314696, 0.7883464, 0.7409511, 0.6895405
    .single 0.55557024, 0.61523163, 0.671559, 0.7242471
    // m = 4, block 5
    .single 0.5555702, 0.53499764, 0.5141027, 0.4928982
    .single 0.83146966, 0.8448536, 0.85772866, 0.87008697
    .single -0.9807853, -0.9924795, -0.99879545, -0.9996988
    .single 0.19509031, 0.1224107, 0.049067486, -0.024541385
    // m = 8, block 2
    .single 0.9238795, 0.9039893, 0.88192123, 0.8577286
    .single 0.38268346, 0.42755508, 0.47139674, 0.51410276
    .single 0.38268343, 0.24298012, 0.098017134, -0.04906774
    .single 0.9238795, 0.97003126, 0.9951847, 0.99879545
    // m = 4, block 6
    .single 0.8314696, 0.8175848, 0.8032075, 0.7883464
    .single 0.55557024, 0.5758082, 0.5956993, 0.61523163
    .single -0.19509032, -0.26671284, -0.33688992, -0.40524134
    .single 0.98078525, 0.96377605, 0.94154406, 0.9142097
    // m = 4, block 7
    .single 0.19509023, 0.17096186, 0.1467305, 0.122410625
    .single 0.9807853, 0.98527765, 0.9891765, 0.99247956
    .single -0.55557, -0.4928982, -0.42755494, -0.3598951
    .single -0.8314698, -0.87008697, -0.9039894, -0.93299276
    // m = 8, block 3
    .single 0.38268343, 0.33688983, 0.29028463, 0.24298012
    .single 0.9238795, 0.94154406, 0.95694035, 0.97003126
    .single -0.9238795, -0.85772854, -0.7730104, -0.6715589
    .single -0.38268343, -0.5141029, -0.6343934, -0.7409512
    // m = 4, block 8
    .single 0.9951847, 0.99247956, 0.9891765, 0.98527765
    .single 0.09801714, 0.12241068, 0.14673047, 0.1709619
    .single 0.95694035, 0.9329928, 0.9039893, 0.87008697
    .single 0.29028466, 0.35989505, 0.42755508, 0.49289823
    // m = 4, block 9
    .single 0.6343933, 0.6152316, 0.5956993, 0.57580817
    .single 0.77301043, 0.7883464, 0.8032075, 0.8175848
    .single -0.88192135, -0.9142098, -0.9415441, -0.96377605
    .single 0.47139663, 0.40524122, 0.3368898, 0.26671273
    // m = 8, block 4
    .single 0.98078525, 0.97003126, 0.95694035, 0.94154406
    .single 0.19509032, 0.2429802, 0.29028466, 0.33688986
    .single 0.8314696, 0.7409511, 0.6343933, 0.5141027
    .single 0.55557024, 0.671559, 0.77301043, 0.85772866
    // m = 4, block 10
    .single 0.88192123, 0.87008697, 0.8577286, 0.8448536
    .single 0.47139674, 0.49289823, 0.51410276, 0.53499764
    .single 0.098017134, 0.024541136, -0.04906774, -0.12241071
    .single 0.9951847, 0.9996988, 0.99879545, 0.9924795
    // m = 4, block 11
    .single 0.29028463, 0.26671275, 0.24298012, 0.21910122
    .single 0.95694035, 0.96377605, 0.97003126, 0.9757021
    .single -0.7730104, -0.72424704, -0.6715589, -0.6152316
    .single -0.6343934, -0.6895406, -0.7409512, -0.78834647
    // m = 8, block 5
    .single 0.5555702, 0.5141027, 0.47139665, 0.4275551
    .single 0.83146966, 0.85772866, 0.8819213, 0.9039893
    .single -0.9807853, -0.99879545, -0.9951847, -0.97003126
    .single 0.19509031, 0.049067486, -0.09801727, -0.24298024
    // m = 4, block 12
    .single 0.95694035, 0.94952816, 0.94154406, 0.9329928
    .single 0.29028466, 0.31368175, 0.33688986, 0.35989505
    .single 0.6343933, 0.57580817, 0.5141027, 0.4496113
    .single 0.77301043, 0.8175848, 0.85772866, 0.8932243
    // m = 4, block 13
    .single 0.47139665, 0.4496113, 0.4275551, 0.40524128
    .single 0.8819213, 0.8932243, 0.9039893, 0.9142098
    .single -0.9951847, -0.98527765, -0.97003126, -0.94952816
    .single -0.09801727, -0.17096199, -0.24298024, -0.31368178
    // m = 8, block 6
    .single 0.8314696, 0.8032075, 0.77301043, 0.7409511
    .single 0.55557024, 0.5956993, 0.63439333, 0.671559
    .single -0.19509032, -0.33688992, -0.47139683, -0.59569937
    .single 0.98078525, 0.94154406, 0.88192123, 0.8032075
    // m = 4, block 14
    .single 0.77301043, 0.7572088, 0.7409511, 0.7242471
    .single 0.63439333, 0.65317285, 0.671559, 0.68954057
    .single -0.47139683, -0.5349977, -0.59569937, -0.65317285
    .single 0.88192123, 0.8448535, 0.8032075, 0.7572088
    // m = 4, block 15
    .single 0.098017134, 0.07356449, 0.04906765, 0.024541136
    .single 0.9951847, 0.99729043, 0.99879545, 0.9996988
    .single -0.29028454, -0.2191009, -0.14673041, -0.07356428
    .single -0.95694035, -0.9757022, -0.9891765, -0.9972905
    // m = 8, block 7
    .single 0.19509023, 0.1467305, 0.098017134, 0.04906765
    .single 0.9807853, 0.9891765, 0.9951847, 0.99879545
    .single -0.55557, -0.42755494, -0.29028454, -0.14673041
    .single -0.8314698, -0.9039894, -0.95694035, -0.9891765
    // m = 16, block 0
    .single 1.0, 0.9951847, 0.98078525, 0.95694035
    .single 0.0, 0.09801714, 0.19509032, 0.29028466
    .single 1.0, 0.95694035, 0.8314696, 0.6343933
    .single 0.0, 0.29028466, 0.55557024, 0.77301043
    // m = 16, block 1
    .single 0.70710677, 0.6343933, 0.5555702, 0.47139665
    .single 0.70710677, 0.77301043, 0.83146966, 0.8819213
    .single -0.70710677, -0.88192135, -0.9807853, -0.9951847
    .single 0.70710677, 0.47139663, 0.19509031, -0.09801727
    // m = 16, block 2
    .single 0.9238795, 0.88192123, 0.8314696, 0.77301043
    .single 0.38268346, 0.47139674, 0.55557024, 0.63439333
    .single 0.38268343, 0.098017134, -0.19509032, -0.47139683
    .single 0.9238795, 0.9951847, 0.98078525, 0.88192123
    // m = 16, block 3
    .single 0.38268343, 0.29028463, 0.19509023, 0.098017134
    .single 0.9238795, 0.95694035, 0.9807853, 0.9951847
    .single -0.9238795, -0.7730104, -0.55557, -0.29028454
    .single -0.38268343, -0.6343934, -0.8314698, -0.95694035
    // m = 32, block 0
    .single 1.0, 0.98078525, 0.9238795, 0.8314696
    .single 0.0, 0.19509032, 0.38268346, 0.55557024
    .single 1.0, 0.8314696, 0.38268343, -0.19509032
    .single 0.0, 0.55557024, 0.9238795, 0.98078525
    // m = 32, block 1
    .single 0.70710677, 0.5555702, 0.38268343, 0.19509023
    .single 0.70710677, 0.83146966, 0.9238795, 0.9807853
    .single -0.70710677, -0.9807853, -0.9238795, -0.55557
    .single 0.70710677, 0.19509031, -0.38268343, -0.8314698
