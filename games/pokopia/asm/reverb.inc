// Pokopia's reverb: its twelve echo lines and its all-pass filters, for the
// versions' 82-reverb.s. The game runs them one line and one sample at a
// time. This code takes four lines and four samples together, and eight
// samples of an all-pass filter, with the same operations in the same order
// for every number: the sound is the same to the bit.
//
// The including file defines the branches back into the game: COMBS_DONE,
// ALLPASS_DONE and, for the case left to the game's own code, COMBS_LINE (its
// function for one line) and COMBS_GAME (its loop, after the first line). The
// code uses registers the game's function has saved, and v0..v7, v16..v31.

    .text
    .global combs
    .global allpass

    .equ    ROUND, 64                   // samples of a round

// The echo lines, in place of the game's loop over them. w20 samples, x21
// the game's table (a gain for each channel and line), x22 a gain for each
// sample, w23 channels, x24 the lines, x25 the output (all samples of a
// channel, then the next), x27 the input of the lines 0..5, [x29, -16] of
// 6..11, [x29, -4] the sample from which the lines change their length.
// A sample of a line:
//   d = buf[r++] * gain,  x = a * d,  y = c3 * y + (c1 * x + c2 * last x)
//   buf[w++] = input + y,  out = b * d
// Four lines run in the four lanes. Then each channel adds the lines, in the
// game's order.

// One sample of the four lines. v21 the last x of each, v22 the last y.
.macro LINES1
    ldr     s0, [x0], #4
    ldr     s5, [x2], #4
    ld1     {v0.s}[1], [x1], #4
    ld1     {v5.s}[1], [x3], #4
    ld1r    {v1.4s}, [x10], #4
    ld1r    {v2.2s}, [x8], #4
    ld1r    {v3.2s}, [x9], #4
    fmul    v23.4s, v19.4s, v21.4s
    ins     v0.d[1], v5.d[0]
    ins     v2.d[1], v3.d[0]
    fmul    v0.4s, v0.4s, v1.4s
    fmul    v21.4s, v16.4s, v0.4s
    fmul    v4.4s, v17.4s, v0.4s
    fmla    v23.4s, v21.4s, v18.4s
    fmla    v23.4s, v22.4s, v20.4s
    mov     v22.16b, v23.16b
    fadd    v2.4s, v2.4s, v23.4s
    add     x17, x11, #ROUND * 4
    add     x26, x11, #ROUND * 8
    add     x28, x11, #ROUND * 12
    st1     {v4.s}[0], [x11], #4
    st1     {v4.s}[1], [x17]
    st1     {v4.s}[2], [x26]
    st1     {v4.s}[3], [x28]
    st1     {v2.s}[0], [x4], #4
    st1     {v2.s}[1], [x5], #4
    st1     {v2.s}[2], [x6], #4
    st1     {v2.s}[3], [x7], #4
.endm

// Four samples of line \k: its output, its x and, in \v, c1 * x + c2 * last x.
// v6 the four gains; \last ends in the line's last x.
.macro FOUR k, r, last, v
    ldr     q0, [\r], #16
    fmul    v0.4s, v0.4s, v6.4s
    fmul    v1.4s, v0.4s, v17.s[\k]
    fmul    v2.4s, v0.4s, v16.s[\k]
    str     q1, [x11, #\k * ROUND * 4]
    ext     v3.16b, \last\().16b, v2.16b, #12
    mov     \last\().16b, v2.16b
    fmul    \v\().4s, v3.4s, v19.s[\k]
    fmla    \v\().4s, v2.4s, v18.s[\k]
.endm

// Rows to columns: a, b, c, d into \o0..\o3 (v4, v5, v7, v23 are used).
.macro TURN4 a, b, c, d, o0, o1, o2, o3
    trn1    v4.4s, \a\().4s, \b\().4s
    trn2    v5.4s, \a\().4s, \b\().4s
    trn1    v7.4s, \c\().4s, \d\().4s
    trn2    v23.4s, \c\().4s, \d\().4s
    trn1    \o0\().2d, v4.2d, v7.2d
    trn1    \o1\().2d, v5.2d, v23.2d
    trn2    \o2\().2d, v4.2d, v7.2d
    trn2    \o3\().2d, v5.2d, v23.2d
.endm

// w12 = 0 if a value written now is read again within the next four samples.
.macro NEAR r, w, size
    subs    w13, \w, \r
    add     w15, w13, \size
    csel    w13, w15, w13, lo
    sub     w13, w13, #1
    cmp     w13, #3
    csel    w12, w12, wzr, hs
.endm

// Line \k of the group: its read and write address, and \n cut to what is
// left up to the end of its buffer.
.macro WHERE k, r, w, n
    ldr     x26, [x24, #\k * 0x70 + 32]
    ldr     w17, [x24, #\k * 0x70 + 40]
    ldr     w28, [x24, #\k * 0x70 + 72]
    ldr     w30, [x24, #\k * 0x70 + 76]
    NEAR    w17, w28, w30
    add     \r, x26, x17, lsl #2
    add     \w, x26, x28, lsl #2
    sub     w17, w30, w17
    sub     w28, w30, w28
    cmp     w17, \n
    csel    \n, w17, \n, lo
    cmp     w28, \n
    csel    \n, w28, \n, lo
.endm

// Line \k's read and write index, \n samples on.
.macro MOVE k, n
    ldr     w17, [x24, #\k * 0x70 + 40]
    ldr     w28, [x24, #\k * 0x70 + 72]
    ldr     w30, [x24, #\k * 0x70 + 76]
    add     w17, w17, \n
    add     w28, w28, \n
    cmp     w17, w30
    csel    w17, w17, wzr, lo
    cmp     w28, w30
    csel    w28, w28, wzr, lo
    str     w17, [x24, #\k * 0x70 + 40]
    str     w28, [x24, #\k * 0x70 + 72]
.endm

    .p2align 4
combs:
    ldur    w8, [x29, #-4]
    cmp     w8, w20
    b.ne    .Lgame
    sub     sp, sp, #ROUND * 16 + 16
    mov     w19, #3                     // groups of four lines
.Lgroup:
    add     x9, x24, #0x70
    add     x10, x24, #0xe0
    add     x11, x24, #0x150
    ldp     q0, q1, [x24]               // a, b, c1, c2, c3, last x, y
    ldp     q2, q3, [x9]
    ldp     q4, q5, [x10]
    ldp     q6, q7, [x11]
    trn1    v24.4s, v0.4s, v2.4s
    trn2    v25.4s, v0.4s, v2.4s
    trn1    v26.4s, v4.4s, v6.4s
    trn2    v27.4s, v4.4s, v6.4s
    trn1    v28.4s, v1.4s, v3.4s
    trn2    v29.4s, v1.4s, v3.4s
    trn1    v30.4s, v5.4s, v7.4s
    trn2    v31.4s, v5.4s, v7.4s
    trn1    v16.2d, v24.2d, v26.2d      // a
    trn1    v17.2d, v25.2d, v27.2d      // b
    trn2    v18.2d, v24.2d, v26.2d      // c1
    trn2    v19.2d, v25.2d, v27.2d      // c2
    trn1    v20.2d, v28.2d, v30.2d      // c3
    trn1    v21.2d, v29.2d, v31.2d      // last x
    trn2    v22.2d, v28.2d, v30.2d      // y
    ldur    x26, [x29, #-16]
    cmp     w19, #3
    csel    x8, x27, x26, hs            // the input of the lines 0, 1
    cmp     w19, #2
    csel    x8, x27, x8, eq
    csel    x9, x27, x26, hi            // and of 2, 3
    mov     x10, x22
    mov     w13, wzr                    // samples done
.Lround:
    sub     w14, w20, w13
    mov     w15, #ROUND
    cmp     w14, w15
    csel    w14, w14, w15, lo           // samples of this round
    mov     w15, w14                    // and of them left
    mov     x11, sp
.Lrun:
    mov     w16, w15                    // samples up to the next buffer end
    mov     w12, #-4                    // and of them in fours
    str     w13, [sp, #ROUND * 16]
    str     w15, [sp, #ROUND * 16 + 4]
    WHERE   0, x0, x4, w16
    WHERE   1, x1, x5, w16
    WHERE   2, x2, x6, w16
    WHERE   3, x3, x7, w16
    ldr     w13, [sp, #ROUND * 16]
    ldr     w15, [sp, #ROUND * 16 + 4]
    and     w12, w12, w16
    sub     w30, w16, w12
    cbz     w12, 2f
    dup     v24.4s, v21.s[0]
    dup     v25.4s, v21.s[1]
    dup     v26.4s, v21.s[2]
    dup     v27.4s, v21.s[3]
1:  ldr     q6, [x10], #16
    FOUR    0, x0, v24, v28
    FOUR    1, x1, v25, v29
    FOUR    2, x2, v26, v30
    FOUR    3, x3, v27, v31
    add     x11, x11, #16
    TURN4   v28, v29, v30, v31, v0, v1, v2, v3
    fmla    v0.4s, v22.4s, v20.4s
    fmla    v1.4s, v0.4s, v20.4s
    fmla    v2.4s, v1.4s, v20.4s
    fmla    v3.4s, v2.4s, v20.4s
    mov     v22.16b, v3.16b
    TURN4   v0, v1, v2, v3, v28, v29, v30, v31
    ldr     q0, [x8], #16
    ldr     q1, [x9], #16
    fadd    v28.4s, v0.4s, v28.4s
    fadd    v29.4s, v0.4s, v29.4s
    fadd    v30.4s, v1.4s, v30.4s
    fadd    v31.4s, v1.4s, v31.4s
    str     q28, [x4], #16
    str     q29, [x5], #16
    str     q30, [x6], #16
    str     q31, [x7], #16
    subs    w12, w12, #4
    b.ne    1b
    trn2    v24.4s, v24.4s, v25.4s
    trn2    v26.4s, v26.4s, v27.4s
    trn2    v21.2d, v24.2d, v26.2d
2:  cbz     w30, 3f
    LINES1
    sub     w30, w30, #1
    b       2b
3:  MOVE    0, w16
    MOVE    1, w16
    MOVE    2, w16
    MOVE    3, w16
    subs    w15, w15, w16
    b.ne    .Lrun

    mov     w17, wzr                    // channel
    mov     x26, x21
5:  cmp     w17, #3                     // the bass channel has no reverb
    b.eq    9f
    ldr     q5, [x26]                   // its gains for the four lines
    mul     w0, w17, w20
    add     w0, w0, w13
    add     x0, x25, w0, uxtw #2
    mov     x11, sp
    subs    w12, w14, #4
    b.lo    7f
6:  ldr     q4, [x0], #16
    ldr     q1, [x11, #ROUND * 4]
    ldr     q2, [x11, #ROUND * 8]
    ldr     q3, [x11, #ROUND * 12]
    ldr     q0, [x11], #16
    fmla    v4.4s, v0.4s, v5.s[0]
    fmla    v4.4s, v1.4s, v5.s[1]
    fmla    v4.4s, v2.4s, v5.s[2]
    fmla    v4.4s, v3.4s, v5.s[3]
    str     q4, [x0, #-16]
    subs    w12, w12, #4
    b.hs    6b
7:  adds    w12, w12, #4                // 0 to 3 samples left
    b.eq    9f
8:  ldr     s4, [x0]
    ldr     s1, [x11, #ROUND * 4]
    ldr     s2, [x11, #ROUND * 8]
    ldr     s3, [x11, #ROUND * 12]
    ldr     s0, [x11], #4
    fmla    s4, s0, v5.s[0]
    fmla    s4, s1, v5.s[1]
    fmla    s4, s2, v5.s[2]
    fmla    s4, s3, v5.s[3]
    str     s4, [x0], #4
    subs    w12, w12, #1
    b.ne    8b
9:  add     x26, x26, #0x30
    add     w17, w17, #1
    cmp     w17, w23
    b.ne    5b

    add     w13, w13, w14
    cmp     w13, w20
    b.ne    .Lround

    // The lines' last x and y.
    add     x9, x24, #0x70 + 20
    add     x10, x24, #0xe0 + 20
    add     x11, x24, #0x150 + 20
    add     x8, x24, #20
    zip1    v0.4s, v21.4s, v22.4s
    zip2    v1.4s, v21.4s, v22.4s
    str     d0, [x8]
    st1     {v0.d}[1], [x9]
    str     d1, [x10]
    st1     {v1.d}[1], [x11]
    add     x24, x24, #0x1c0
    add     x21, x21, #16
    subs    w19, w19, #1
    b.ne    .Lgroup
    add     sp, sp, #ROUND * 16 + 16
    COMBS_DONE

.Lgame:
    // The lines change their length: the game's code, from its first line on.
    mov     x0, x24
    mov     x1, x27
    mov     x2, x19
    mov     x3, x22
    mov     w4, w8
    ldr     w5, [x28]
    mov     w6, w20
    COMBS_LINE
    mov     x8, xzr
    sub     w26, w20, #1
    and     w9, w20, #3
    and     w10, w20, #0xfffffffc
    mov     w11, #0x30
    mov     w12, #0xd5
    COMBS_GAME

// The all-pass filters, in place of the game's loop over the channels: one on
// the channel's early echoes, one or two on the output. w21 samples, w22 channels, x19 the
// reverb, x25 the output, [x29, -32] its buffers. A sample:
//   s = data + g * buf[r++],  data = buf - g * s,  buf[w++] = s
    .p2align 4
allpass:
    ldur    x10, [x29, #-32]
    mov     w11, #24
    umaddl  x10, w21, w11, x10          // the channel's early echoes
    mov     x11, x25                    // its output
    ldr     x12, [x19, #16]             // its filters
    ldrb    w13, [x19, #79]             // 1: only two filters
    mov     w14, wzr
.Lchannel:
    cmp     w14, #3
    b.eq    1f
    mov     x0, x12
    mov     x1, x10
    bl      .Lfilter
    add     x0, x12, #56
    mov     x1, x11
    bl      .Lfilter
    cbnz    w13, 1f
    add     x0, x12, #112
    mov     x1, x11
    bl      .Lfilter
1:  add     x10, x10, w21, uxtw #2
    add     x11, x11, w21, uxtw #2
    add     x12, x12, #168
    add     w14, w14, #1
    cmp     w14, w22
    b.ne    .Lchannel
    ALLPASS_DONE

    .p2align 4
.Lfilter:                               // x0 the filter, x1 the samples
    ldr     s0, [x0]
    ldr     x3, [x0, #8]
    ldr     w4, [x0, #16]               // r
    ldp     w5, w6, [x0, #48]           // w, size
    mov     w2, w21
2:  sub     w7, w6, w4                  // samples up to the buffer's end
    sub     w8, w6, w5
    cmp     w7, w2
    csel    w7, w7, w2, lo
    cmp     w8, w7
    csel    w7, w8, w7, lo
    add     x8, x3, w4, uxtw #2
    add     x9, x3, w5, uxtw #2
    // eight at a time, unless a value is read again within eight samples
    subs    w15, w5, w4
    csel    w16, w6, wzr, lo
    add     w15, w15, w16
    sub     w15, w15, #1
    cmp     w15, #7
    mov     w16, w7
    b.lo    4f
    subs    w16, w7, #8
    b.lo    3f
5:  ldp     q2, q3, [x8], #32
    ldp     q4, q5, [x1], #32
    fmla    v4.4s, v2.4s, v0.s[0]
    fmla    v5.4s, v3.4s, v0.s[0]
    fmls    v2.4s, v4.4s, v0.s[0]
    fmls    v3.4s, v5.4s, v0.s[0]
    stp     q4, q5, [x9], #32
    stp     q2, q3, [x1, #-32]
    subs    w16, w16, #8
    b.hs    5b
3:  adds    w16, w16, #8
    b.eq    6f
4:  ldr     s2, [x8], #4
    ldr     s4, [x1]
    fmadd   s4, s2, s0, s4
    fmsub   s2, s4, s0, s2
    str     s4, [x9], #4
    str     s2, [x1], #4
    subs    w16, w16, #1
    b.ne    4b
6:  add     w4, w4, w7
    add     w5, w5, w7
    cmp     w4, w6
    csel    w4, w4, wzr, lo
    cmp     w5, w6
    csel    w5, w5, wzr, lo
    subs    w2, w2, w7
    b.ne    2b
    str     w4, [x0, #16]
    str     w5, [x0, #48]
    ret
