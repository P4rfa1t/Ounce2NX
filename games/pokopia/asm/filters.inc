// Pokopia's two sound filters, for the versions' 80-audio.s. The game runs
// them on its audio thread for every voice (rain and water play many), one
// for one channel, one for more.
//
// The filter object: coefficients c0..c4 at +0x08..+0x18, the number of
// channel states n at +0x1c, from +0x24 the input history (x1, x2) of each
// channel, then the output history (y1, y2) of each. Per sample:
//   y = x1*c1, + x0*c0, + x2*c2, + y1*c3, + y2*c4
// summed in that order with fused multiply-adds. Both functions then clear
// the states of the channels they did not filter.
//
// Each sample waits for the one before, so taking the game's sum as it is
// saves little. The long form writes y = x0*c0 + s: s, the part that
// remembers, follows from its own last two values and the inputs before x0,
// and its next eight values can be written out from the same two. They are
// summed as the last value plus small terms, which also makes the result
// more exact than the game's: at low cut-off frequencies, where the game's
// rounding errors add up, by 10 dB and more. A filter object works the same
// before and after, so both forms can take turns.
//
// The cave is read-only and both are leaf functions: no stack, no variables,
// only caller-saved registers (x4..x15, v0..v7, v16..v31). The including file
// defines MULTI_GAME, the branch into the game's own path for one channel.

    .text
    .global bq_mono
    .global bq_multi

// One sample of the one-channel filter, at [x1 + off]: the new input goes to
// x0 and the output to t. y2*c4 is added before y1*c3 (the game: after), so
// a sample waits for one multiply-add on the last output, not two and a move.
.macro MONO_STEP x0, x1, x2, t, y1, y2, off
    ldr     \x0, [x1, #\off]
    fmul    \t, \x1, s17
    fmadd   \t, \x0, s16, \t
    fmadd   \t, \x2, s18, \t
    fmadd   \t, \y2, s20, \t
    fmadd   \t, \y1, s19, \t
    str     \t, [x1, #\off]
.endm

// The factors of the long form, from the coefficients of the filter x0:
//   v16..v20  what the last two inputs and the first three new ones give to
//             the four samples of a step
//   v21, v22  what the last two samples of a step's own part give to the
//             next four
//   v23, v24  D, how far eight samples move from a kept value of 1
//   v25, v26  B, what the difference of the last two gives to them
//   v27       the signs of a kept value that turns each sample (c3 < 0)
//   v28       c0
// h(j) is the answer of the part that remembers to one 1, j samples later.
.macro FACTORS
    ldp     s28, s0, [x0, #0x08]    // c0, c1
    ldp     s1, s31, [x0, #0x10]    // c2, c3
    ldr     s7, [x0, #0x18]         // c4
    fmov    s6, #1.0
    fmov    s5, #-1.0
    fcmp    s31, #0.0
    fcsel   s5, s6, s5, ge          // the sign of a turn
    fmadd   s0, s28, s31, s0        // c0 * c3 + c1: what an input adds
    fmadd   s1, s28, s7, s1         // c0 * c4 + c2: and one sample later
    fabs    s2, s31
    fsub    s2, s2, s6
    fadd    s2, s2, s7              // |c3| - 1 + c4: a kept value's step
    fmadd   s3, s31, s31, s7        // h2
    fmul    s4, s7, s31
    fmadd   s16, s31, s3, s4        // h3
    fmul    s17, s7, s3
    fmadd   s18, s31, s16, s17      // h4
    mov     v19.16b, v6.16b
    ins     v19.s[1], v31.s[0]
    ins     v19.s[2], v3.s[0]
    ins     v19.s[3], v16.s[0]      // h0..h3
    ext     v21.16b, v19.16b, v18.16b, #4
    fmul    v22.4s, v19.4s, v7.s[0]
    fmul    v26.4s, v21.4s, v16.s[0]
    fmla    v26.4s, v22.4s, v3.s[0] // h4..h7
    movi    v30.2d, #0
    ext     v20.16b, v30.16b, v19.16b, #12
    fmul    v17.4s, v19.4s, v0.s[0]
    fmla    v17.4s, v20.4s, v1.s[0]
    fmul    v16.4s, v19.4s, v1.s[0]
    ext     v18.16b, v30.16b, v17.16b, #12
    ext     v19.16b, v30.16b, v17.16b, #8
    ext     v20.16b, v30.16b, v17.16b, #4
    fmul    s0, s5, s2              // the step with its sign: samples 0, 2
    fmadd   s1, s31, s0, s2
    fmadd   s3, s7, s0, s0
    fmadd   s4, s7, s1, s2
    fmadd   s3, s31, s1, s3
    fmadd   s4, s31, s3, s4
    mov     v23.16b, v0.16b
    ins     v23.s[1], v1.s[0]
    ins     v23.s[2], v3.s[0]
    ins     v23.s[3], v4.s[0]
    mov     v24.16b, v23.16b
    fmla    v24.4s, v21.4s, v4.s[0]
    fmla    v24.4s, v22.4s, v3.s[0]
    fneg    s2, s5
    fmul    s7, s7, s2
    fmul    v25.4s, v22.4s, v2.s[0]
    fmul    v26.4s, v26.4s, v7.s[0]
    movi    v4.4s, #0x80, lsl #24
    ushr    v4.2d, v4.2d, #32
    dup     v27.4s, v5.s[0]
    and     v27.16b, v27.16b, v4.16b
.endm

// \g += what the last inputs \p (lanes 3 and 2) and the new ones \x give to
// four samples.
.macro INPUTS g, p, x
    fmul    \g\().4s, v16.4s, \p\().s[2]
    fmla    \g\().4s, v17.4s, \p\().s[3]
    fmla    \g\().4s, v18.4s, \x\().s[0]
    fmla    \g\().4s, v19.4s, \x\().s[1]
    fmla    \g\().4s, v20.4s, \x\().s[2]
.endm

// Of the kept part \s (lanes 3 and 2: the last two samples): \b the last one,
// with the signs of a turn, and lane 2 of \e the difference of the two.
.macro KEPT s, b, e
    dup     \b\().4s, \s\().s[3]
    eor     \e\().16b, \s\().16b, v27.16b
    fsub    \e\().4s, \b\().4s, \e\().4s
    eor     \b\().16b, \b\().16b, v27.16b
.endm

// Goes to \short unless the long form is as exact as the game's for this
// filter: a high-pass filter (c1 < 0) is only with c3 >= 1.95, below about
// 190 Hz. Above, x0*c0 and s nearly cancel for a low tone.
.macro LONG_OR short
    movz    w15, #0x3ff9, lsl #16   // 1.95
    movk    w15, #0x999a
    ldr     s0, [x0, #0x0c]
    ldr     s1, [x0, #0x14]
    fmov    s2, w15
    fcmp    s0, #0.0
    fccmp   s1, s2, #0, lt
    b.lt    \short
.endm

// The one-channel filter: x0 the filter, x1 the samples (filtered in place),
// w2 how many. The long form takes eight samples a round, the rest and short
// runs go one by one; there results may differ from the game's in the last
// bit.
    .p2align 4
bq_mono:
    ldr     w10, [x0, #0x1c]
    add     x8, x0, #0x24
    add     x9, x8, w10, uxtw #3
    cmp     w2, #32
    b.lo    .Lmono_short
    LONG_OR .Lmono_short
    FACTORS
    ldr     d3, [x8]                // x1, x2
    ldr     d2, [x9]                // y1, y2
    fmls    v2.2s, v3.2s, v28.s[0]  // the part that remembers: y - c0 * x
    rev64   v3.2s, v3.2s
    rev64   v2.2s, v2.2s
    ins     v3.d[1], v3.d[0]
    ins     v2.d[1], v2.d[0]
    lsr     w11, w2, #3
    and     w2, w2, #7
.Lmono_long:
    ldp     q4, q5, [x1], #32
    INPUTS  v0, v3, v4
    INPUTS  v1, v4, v5
    mov     v3.16b, v5.16b
    KEPT    v2, v6, v7
    fmla    v1.4s, v21.4s, v0.s[3]
    fmla    v1.4s, v22.4s, v0.s[2]
    fmla    v0.4s, v23.4s, v2.s[3]
    fmla    v1.4s, v24.4s, v2.s[3]
    fmla    v0.4s, v25.4s, v7.s[2]
    fmla    v1.4s, v26.4s, v7.s[2]
    fadd    v0.4s, v6.4s, v0.4s
    fadd    v2.4s, v6.4s, v1.4s
    fmla    v0.4s, v4.4s, v28.s[0]
    mov     v1.16b, v2.16b
    fmla    v1.4s, v5.4s, v28.s[0]
    stp     q0, q1, [x1, #-32]
    subs    w11, w11, #1
    b.ne    .Lmono_long
    ext     v3.16b, v3.16b, v3.16b, #8
    ext     v1.16b, v1.16b, v1.16b, #8
    rev64   v3.2s, v3.2s
    rev64   v1.2s, v1.2s
    str     d3, [x8]
    str     d1, [x9]
.Lmono_short:
    ldp     s0, s1, [x8]            // x1, x2
    ldp     s2, s3, [x9]            // y1, y2
    ldp     s16, s17, [x0, #0x08]   // c0, c1
    ldp     s18, s19, [x0, #0x10]   // c2, c3
    ldr     s20, [x0, #0x18]        // c4
    // Three samples a round. Inputs live in s0, s1, s4 and outputs in s2,
    // s3, s5; their roles turn each sample, so no value is moved.
    subs    w11, w2, #3
    b.lo    .Lmono_rest
.Lmono_round:
    MONO_STEP s4, s0, s1, s5, s2, s3, 0
    MONO_STEP s1, s4, s0, s3, s5, s2, 4
    MONO_STEP s0, s1, s4, s2, s3, s5, 8
    add     x1, x1, #12
    subs    w11, w11, #3
    b.hs    .Lmono_round
.Lmono_rest:
    adds    w11, w11, #3            // 0, 1 or 2 samples left
    b.eq    .Lmono_save0
    MONO_STEP s4, s0, s1, s5, s2, s3, 0
    cmp     w11, #1
    b.eq    .Lmono_save1
    MONO_STEP s1, s4, s0, s3, s5, s2, 4
    stp     s1, s4, [x8]
    stp     s3, s5, [x9]
    b       .Lmono_clear
.Lmono_save1:
    stp     s4, s0, [x8]
    stp     s5, s2, [x9]
    b       .Lmono_clear
.Lmono_save0:
    stp     s0, s1, [x8]
    stp     s2, s3, [x9]
.Lmono_clear:                       // channels 1..n-1
    cmp     w10, #2
    b.lo    .Lmono_done
    mov     w11, #1
.Lmono_clear_one:
    str     xzr, [x8, x11, lsl #3]
    str     xzr, [x9, x11, lsl #3]
    add     w11, w11, #1
    cmp     w11, w10
    b.lo    .Lmono_clear_one
.Lmono_done:
    ret

// One frame of g channels side by side: inputs from [x6], outputs to [x7],
// both then a frame on (x13 bytes). The game's operations in the game's
// order, a channel to a lane.
.macro FRAME g, x0, x1, x2, t, y1, y2
  .if \g == 1
    ld1     {\x0\().s}[0], [x6], x13
    fmul    \t\().2s, \x1\().2s, v16.s[1]
    fmla    \t\().2s, \x0\().2s, v16.s[0]
    fmla    \t\().2s, \x2\().2s, v16.s[2]
    fmla    \t\().2s, \y1\().2s, v16.s[3]
    fmla    \t\().2s, \y2\().2s, v17.s[0]
    st1     {\t\().s}[0], [x7], x13
  .elseif \g == 2
    ld1     {\x0\().2s}, [x6], x13
    fmul    \t\().2s, \x1\().2s, v16.s[1]
    fmla    \t\().2s, \x0\().2s, v16.s[0]
    fmla    \t\().2s, \x2\().2s, v16.s[2]
    fmla    \t\().2s, \y1\().2s, v16.s[3]
    fmla    \t\().2s, \y2\().2s, v17.s[0]
    st1     {\t\().2s}, [x7], x13
  .else
    ld1     {\x0\().4s}, [x6], x13
    fmul    \t\().4s, \x1\().4s, v16.s[1]
    fmla    \t\().4s, \x0\().4s, v16.s[0]
    fmla    \t\().4s, \x2\().4s, v16.s[2]
    fmla    \t\().4s, \y1\().4s, v16.s[3]
    fmla    \t\().4s, \y2\().4s, v17.s[0]
    st1     {\t\().4s}, [x7], x13
  .endif
.endm

// The histories of g channels: v0 x1, v1 x2 from [x4]; v2 y1, v3 y2 from [x5].
.macro HISTORY op, g
  .if \g == 1
    \op     {v0.s, v1.s}[0], [x4]
    \op     {v2.s, v3.s}[0], [x5]
  .elseif \g == 2
    \op     {v0.2s, v1.2s}, [x4]
    \op     {v2.2s, v3.2s}, [x5]
  .else
    \op     {v0.4s, v1.4s}, [x4]
    \op     {v2.4s, v3.4s}, [x5]
  .endif
.endm

// All frames of g channels. Three frames a round; inputs live in v0, v1, v4
// and outputs in v2, v3, v5, their roles turning each frame.
.macro GROUP g
  .if \g == 1
    movi    v0.2d, #0               // lanes 1..3 stay zero
    movi    v1.2d, #0
    movi    v2.2d, #0
    movi    v3.2d, #0
    movi    v4.2d, #0
    movi    v5.2d, #0
  .endif
    HISTORY ld2, \g
    mov     x7, x6
    subs    w10, w3, #3
    b.lo    .Lrest\@
.Lround\@:
    FRAME   \g, v4, v0, v1, v5, v2, v3
    FRAME   \g, v1, v4, v0, v3, v5, v2
    FRAME   \g, v0, v1, v4, v2, v3, v5
    subs    w10, w10, #3
    b.hs    .Lround\@
.Lrest\@:
    adds    w10, w10, #3            // 0, 1 or 2 frames left
    b.eq    .Lsave\@
    FRAME   \g, v4, v0, v1, v5, v2, v3
    cmp     w10, #1
    b.eq    .Lone\@
    FRAME   \g, v1, v4, v0, v3, v5, v2
    mov     v0.16b, v1.16b          // two left: x1 v1, x2 v4, y1 v3, y2 v5
    mov     v1.16b, v4.16b
    mov     v2.16b, v3.16b
    mov     v3.16b, v5.16b
    b       .Lsave\@
.Lone\@:
    mov     v1.16b, v0.16b          // one left: x1 v4, x2 v0, y1 v5, y2 v2
    mov     v0.16b, v4.16b
    mov     v3.16b, v2.16b
    mov     v2.16b, v5.16b
.Lsave\@:
    HISTORY st2, \g
.endm

// The filter for more channels (entered with w12 = n): x0 the filter, w1 the
// channels in the buffer, x2 the samples (interleaved, filtered in place), w3
// frames. The game filters one channel after the other; this filters four or
// two at once with the game's operations, so the results are the game's to
// the bit. Two channels take the long form, four frames a round, and only
// the rest frame by frame. One channel in the buffer goes to the game's own
// path.
    .p2align 4
bq_multi:
    cmp     w1, #1
    b.ne    .Lmulti_many
    add     x8, x0, #0x24           // the instruction the patch took
    MULTI_GAME
.Lmulti_many:
    ldr     w12, [x0, #0x1c]
    add     x8, x0, #0x24
    add     x9, x8, w12, uxtw #3
    cmp     w12, w1
    csel    w11, w12, w1, lo        // channels to filter: the fewer of the two
    cbz     w3, .Lmulti_clear
    cbz     w11, .Lmulti_clear
    cmp     w1, #2
    ccmp    w11, #2, #0, eq
    ccmp    w3, #16, #0, eq
    b.lo    .Lmulti_short
    LONG_OR .Lmulti_short
    FACTORS
    ldp     d2, d3, [x8]            // x1, x2 of each channel
    ldp     d6, d7, [x9]            // y1, y2
    fmls    v6.2s, v2.2s, v28.s[0]
    fmls    v7.2s, v3.2s, v28.s[0]
    rev64   v2.2s, v2.2s
    rev64   v3.2s, v3.2s
    rev64   v6.2s, v6.2s
    rev64   v7.2s, v7.2s
    ins     v2.d[1], v2.d[0]
    ins     v3.d[1], v3.d[0]
    ins     v6.d[1], v6.d[0]
    ins     v7.d[1], v7.d[0]
    lsr     w10, w3, #2
    and     w3, w3, #3
    mov     x4, x2
.Lmulti_long:
    ld2     {v0.4s, v1.4s}, [x2], #32
    INPUTS  v4, v2, v0
    INPUTS  v5, v3, v1
    KEPT    v6, v29, v30
    KEPT    v7, v31, v24
    mov     v2.16b, v0.16b
    mov     v3.16b, v1.16b
    fmla    v4.4s, v23.4s, v6.s[3]
    fmla    v5.4s, v23.4s, v7.s[3]
    fmla    v4.4s, v25.4s, v30.s[2]
    fmla    v5.4s, v25.4s, v24.s[2]
    fadd    v6.4s, v29.4s, v4.4s
    fadd    v7.4s, v31.4s, v5.4s
    mov     v4.16b, v6.16b
    mov     v5.16b, v7.16b
    fmla    v4.4s, v0.4s, v28.s[0]
    fmla    v5.4s, v1.4s, v28.s[0]
    st2     {v4.4s, v5.4s}, [x4], #32
    subs    w10, w10, #1
    b.ne    .Lmulti_long
    .irp    v, v2, v3, v4, v5
    ext     \v\().16b, \v\().16b, \v\().16b, #8
    rev64   \v\().2s, \v\().2s
    .endr
    stp     d2, d3, [x8]
    stp     d4, d5, [x9]
    cbz     w3, .Lmulti_clear
.Lmulti_short:
    add     x4, x0, #0x08
    ld1     {v16.4s}, [x4]          // c0..c3
    ldr     s17, [x0, #0x18]        // c4
    ubfiz   x13, x1, #2, #32        // a frame: w1 * 4 bytes
    mov     w14, #0                 // the group's first channel
.Lmulti_group:
    sub     w15, w11, w14
    add     x4, x8, x14, lsl #3
    add     x5, x9, x14, lsl #3
    add     x6, x2, x14, lsl #2
    cmp     w15, #4
    b.hs    .Lmulti_four
    cmp     w15, #2
    b.hs    .Lmulti_two
    GROUP   1
    add     w14, w14, #1
    b       .Lmulti_next
.Lmulti_two:
    GROUP   2
    add     w14, w14, #2
    b       .Lmulti_next
.Lmulti_four:
    GROUP   4
    add     w14, w14, #4
.Lmulti_next:
    cmp     w14, w11
    b.lo    .Lmulti_group
.Lmulti_clear:                      // channels w11..n-1
    cmp     w11, w12
    b.hs    .Lmulti_done
.Lmulti_clear_one:
    str     xzr, [x9, x11, lsl #3]
    str     xzr, [x8, x11, lsl #3]
    add     w11, w11, #1
    cmp     w11, w12
    b.lo    .Lmulti_clear_one
.Lmulti_done:
    ret
