// Pokopia: faster echo lines and all-pass filters of the reverb. The code is
// games/pokopia/asm/reverb.inc, the same for every version; here are its
// places in this one. Source of patches/82-reverb.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//
// The last four lines are the sample rate converter: it divides by a scale
// that is always 2^15 (its setters write nothing else), so the conversion
// from a whole number can do that by itself.

//! base = 0x2280
//! patch = @audio:fast main+0x11f7940 0x2a1503e4 0x14000004 reverb: the first echo line with the others
//! patch = @audio:fast main+0x11f7970 0x14000007 b:{combs} reverb: echo lines
//! patch = @audio:fast main+0x11f5ad4 0xf85e03ae b:{allpass} reverb: all-pass filters
//! patch = @audio:fast main+0x123b8e0 0x1e2302a3 0x1e03c6a3 resampler: ucvtf s3,w21,#15
//! patch = @audio:fast main+0x123b8f4 0x1e211863 0xd503201f resampler: no division
//! patch = @audio:fast main+0x123ba84 0x1e2302a0 0x1e03c6a0 resampler, more channels: ucvtf s0,w21,#15
//! patch = @audio:fast main+0x123ba90 0x1e281800 0xd503201f resampler, more channels: no division

.macro COMBS_DONE
    b       main_11f8700
.endm
.macro COMBS_LINE
    bl      main_11f3d60
.endm
.macro COMBS_GAME
    b       main_11f798c
.endm
.macro ALLPASS_DONE
    b       main_11f5c98
.endm

    .include "reverb.inc"
