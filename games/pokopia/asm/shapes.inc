// Pokopia: the test whether a box or a ball is in view, for four planes at a
// time. For the places see the file that includes this one.
//
// The game tests every object against the six planes of what a camera sees, a
// box by the corner that lies furthest inside. For each plane it calls two
// functions, one in the other, which pass the corner back in general
// registers. The jobs that decide what is drawn spent up to a tenth of their
// time there. Here every step is the game's own calculation, in its order and
// with its rounding, with one plane in each lane, so the answer is the same
// for every object.
//
// x0 = the box or ball, x1 = six planes of four numbers. w0 = 1: it reaches
// into all of them.
    .text

// The answer of four planes in v0 (all ones: reached): on, or out with 0.
.macro SHAPES_ALL out
    xtn     v0.4h, v0.4s
    fmov    x9, d0
    cmn     x9, #1
    b.ne    \out
.endm
// v0 = plane . (v5, v6, v7) + its distance <= 0
.macro SHAPES_REACH
    fmul    v0.4s, v0.4s, v5.4s
    fmla    v0.4s, v1.4s, v6.4s
    fmla    v0.4s, v2.4s, v7.4s
    fadd    v0.4s, v0.4s, v3.4s
    fcmle   v0.4s, v0.4s, #0.0
.endm

// The sign of an axis' part of the corner, for each plane: turned unless the
// axis points away from what the plane keeps out. A step of one axis is turned
// or not, never calculated again: that changes nothing but the sign.
.macro SHAPES_SIDE sign, axis
    fmul    \sign\().4s, v0.4s, \axis\().s[0]
    fmla    \sign\().4s, v1.4s, \axis\().s[1]
    fmla    \sign\().4s, v2.4s, \axis\().s[2]
    fcmlt   \sign\().4s, \sign\().4s, #0.0
    bic     \sign\().16b, v31.16b, \sign\().16b
.endm
// One coordinate of the corners: the middle and a step along each axis.
.macro SHAPES_CORNER to, lane
    dup     \to\().4s, v16.s[\lane]
    dup     v26.4s, v20.s[\lane]
    dup     v27.4s, v21.s[\lane]
    dup     v28.4s, v22.s[\lane]
    eor     v26.16b, v26.16b, v23.16b
    eor     v27.16b, v27.16b, v24.16b
    eor     v28.16b, v28.16b, v25.16b
    fadd    \to\().4s, \to\().4s, v26.4s
    fadd    \to\().4s, \to\().4s, v27.4s
    fadd    \to\().4s, \to\().4s, v28.4s
.endm
.macro SHAPES_BOX
    SHAPES_SIDE v23, v17
    SHAPES_SIDE v24, v18
    SHAPES_SIDE v25, v19
    SHAPES_CORNER v5, 0
    SHAPES_CORNER v6, 1
    SHAPES_CORNER v7, 2
    SHAPES_REACH
.endm

    .p2align 4
    .global box_in_view
// A box: its middle, three axes, and how far it reaches along each.
box_in_view:
    ldp     q16, q17, [x0]
    ldp     q18, q19, [x0, #32]
    ldr     q4, [x0, #64]
    ld4     {v0.4s-v3.4s}, [x1]
    add     x1, x1, #32
    movi    v31.4s, #0x80, lsl #24
    fmul    v20.4s, v17.4s, v4.s[0]
    fmul    v21.4s, v18.4s, v4.s[1]
    fmul    v22.4s, v19.4s, v4.s[2]
    SHAPES_BOX
    SHAPES_ALL 1f
    ld4     {v0.4s-v3.4s}, [x1]
    SHAPES_BOX
    SHAPES_ALL 1f
    mov     w0, #1
    ret
1:  mov     w0, wzr
    ret

    .p2align 4
    .global ball_in_view
// A ball: its middle and its radius.
.macro SHAPES_BALL
    fmul    v5.4s, v0.4s, v17.s[0]
    fmul    v6.4s, v1.4s, v17.s[0]
    fmul    v7.4s, v2.4s, v17.s[0]
    fsub    v5.4s, v18.4s, v5.4s
    fsub    v6.4s, v19.4s, v6.4s
    fsub    v7.4s, v20.4s, v7.4s
    SHAPES_REACH
.endm
ball_in_view:
    ldr     q16, [x0]
    ldr     s17, [x0, #16]
    ld4     {v0.4s-v3.4s}, [x1]
    add     x1, x1, #32
    dup     v18.4s, v16.s[0]
    dup     v19.4s, v16.s[1]
    dup     v20.4s, v16.s[2]
    SHAPES_BALL
    SHAPES_ALL 1f
    ld4     {v0.4s-v3.4s}, [x1]
    SHAPES_BALL
    SHAPES_ALL 1f
    mov     w0, #1
    ret
1:  mov     w0, wzr
    ret

// Before the test the game stretches an object's box along the light, to where
// its shadow can fall, and turns it: how far do its eight corners reach along
// each of three axes? It works that out corner by corner. Here four corners
// share a register; again each number is calculated as the game does it.
//
// x21 = the box' lowest and highest corner, x20 = the light's direction, s5 =
// the length of the shadow. The axes: s17 s7 s3, s2 s0 s1, s16 s6 s4. Goes on
// at the game's call that builds the turned box: x0 = where to (x19), x1 = the
// middle, at sp + 16, x2 = the turn, at sp + 32, x3 = the reach, at sp. The
// vector registers the function saved are free.
.macro SHAPES_REACH_ALONG to, x, y, z
    fmul    \to\().4s, v24.4s, \x\().s[0]
    fmla    \to\().4s, v25.4s, \y\().s[0]
    mov     v29.16b, \to\().16b
    fmla    \to\().4s, v26.4s, \z\().s[0]
    fmla    v29.4s, v27.4s, \z\().s[0]
    fabs    \to\().4s, \to\().4s
    fabs    v29.4s, v29.4s
    fmaxnm  \to\().4s, \to\().4s, v29.4s
.endm
    .p2align 4
    .global shadow_box
shadow_box:
    ldp     q18, q19, [x21]
    movi    v21.4s, #0x3f, lsl #24          // 0.5
    mov     w8, #0xcccd                     // 0.1, the least reach
    movk    w8, #0x3dcc, lsl #16
    fadd    v20.4s, v18.4s, v19.4s
    dup     v28.4s, w8
    fmul    v20.4s, v20.4s, v21.4s          // the middle
    fmul    s5, s5, s21
    fsub    v18.4s, v18.4s, v20.4s          // from there to both corners
    fsub    v19.4s, v19.4s, v20.4s
    trn1    v22.4s, v18.4s, v19.4s          // x x z z
    trn2    v23.4s, v18.4s, v19.4s          // y y
    dup     v26.4s, v18.s[2]                // z of the lower four corners
    dup     v27.4s, v19.s[2]                // and of the upper four
    dup     v24.2d, v22.d[0]                // x of either four
    zip1    v25.4s, v23.4s, v23.4s          // y of either four
    SHAPES_REACH_ALONG v18, v17, v7, v3
    SHAPES_REACH_ALONG v19, v2, v0, v1
    SHAPES_REACH_ALONG v22, v16, v6, v4
    fmaxnmp v18.4s, v18.4s, v19.4s
    fmaxnmp v22.4s, v22.4s, v28.4s
    fmaxnmp v18.4s, v18.4s, v22.4s
    ldr     q3, [x20]
    movi    v23.2d, #0
    fmaxnm  v18.4s, v18.4s, v28.4s
    fmul    v3.4s, v3.4s, v5.s[0]
    ins     v23.s[1], v5.s[0]
    mov     x0, x19
    add     x1, sp, #16
    fadd    v18.4s, v18.4s, v23.4s          // half the shadow, along the light
    fadd    v20.4s, v20.4s, v3.4s
    add     x2, sp, #32
    mov     x3, sp
    ins     v18.s[3], wzr
    stp     q18, q20, [sp]
    SHAPES_SHADOW_DONE
