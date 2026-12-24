// Donkey Kong Bananza: any frame rate at the right game speed.
// Source of patches/65-unlocked.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// The controller at main+0x204a18 (asm/60-frame-rate.s) makes each frame's
// work time a present interval of 1, 2 or 3 and a frame rate of 60 / that
// interval, kept at +0x40 and +0x50. The game steps its world by 60 / the
// rate at +0x50 (main+0x1c8c34, main+0x2f28c0, main+0x371ff4 and
// main+0x6b8220), so it only has the right speed at 60, 30 and 20 frames a
// second, and a game whose frames take 35 ms changes between the last two.
//
// With rate:unlocked the rate is the one the game really runs at. The game
// measures the time from one frame's start to the next (framework+0xe8, set
// at main+0x20386c). One hook:
//
// - main+0x204a98 (the division of the frame's work time by the tick rate):
//   the rest of the controller is left out. The time between the last two
//   frames, in refreshes of 60 Hz and at most 4 (a load, the HOME menu),
//   goes into an average over about 8 frames. The rate is 60 / that average,
//   from 20 (the game's own longest step) to the FPS limit. What the steps so
//   far were too short or too long, at most 2 refreshes, is made up for an
//   eighth at a time, so rounding to a whole rate and single long frames
//   leave no error in the speed. The present interval is the longest that
//   still allows the limit (1 without one).
//
// The average and the error are floats at +0x48 and +0x4c, where the
// controller has its counts of slow and fast frames, which only the part
// left out uses. Its reset (main+0x157b530) sets both to 0, which starts the
// average anew.
//
// Registers: x19 the framework, x20 the controller, s1 the ticks a second as
// a float, w8 60 as a float's bits. On at main+0x204b24 with w8 the rate, w9
// the most it may be (+0x24) and w21 the interval; x9..x11 and s0..s7 are
// free there.
//! base = 0x960
//! option = rate:game off Frame rate mode: Game's choice
//! option = rate:unlocked on Frame rate mode: Unlocked
//! note = rate:game 60, 30 or 20 fps, changes with the load
//! note = rate:unlocked Any frame rate up to the FPS limit, at the right game speed
//! patch = @rate:unlocked main+0x204a98 0x1e211800 b:{rate} Frame rate mode: the rate from the time between frames
//! scene_size = cave+0x95c 0x0 0x0 limit Frame rate mode: the FPS limit
    .text
    .p2align 4
rate:
    fmov    s2, w8                  // 60
    ldr     x9, [x19, #0xe8]
    scvtf   s0, x9
    fdiv    s0, s0, s1
    fmul    s0, s0, s2              // refreshes between the last two frames
    fmov    s3, #4.0
    fminnm  s0, s0, s3
    ldp     s4, s5, [x20, #0x48]    // the average, the error
    fmov    s3, #1.0
    fcmp    s4, s3
    fcsel   s4, s0, s4, lt          // none yet
    fsub    s6, s0, s4
    fmov    s7, #0.125
    fmadd   s4, s6, s7, s4
    ldr     s6, [x20, #0x50]
    scvtf   s6, s6
    fdiv    s6, s2, s6              // the step the game took for them
    fsub    s6, s0, s6
    fadd    s5, s5, s6
    fmov    s6, #2.0
    fminnm  s5, s5, s6
    fmov    s6, #-2.0
    fmaxnm  s5, s5, s6
    stp     s4, s5, [x20, #0x48]
    fmadd   s0, s5, s7, s4
    fmaxnm  s0, s0, s3              // at least one refresh
    fdiv    s0, s2, s0
    fcvtas  w8, s0
    ldr     w9, rate - 4            // the FPS limit, 60 without one
    cmp     w8, w9
    csel    w8, w9, w8, gt
    mov     w10, #20
    cmp     w8, w10
    csel    w8, w10, w8, lt
    mov     w10, #60
    udiv    w21, w10, w9
    str     w21, [x20, #0x40]
    ldr     w9, [x20, #0x24]
    b       main_204b24
