// Pokopia: faster echo lines and all-pass filters of the reverb. The code is
// games/pokopia/asm/reverb.inc, the same for every version; here are its
// places in this one. Source of patches/82-reverb.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//
// The last four lines are the sample rate converter: it divides by a scale
// that is always 2^15 (its setters write nothing else), so the conversion
// from a whole number can do that by itself.

//! base = 0x2280
//! patch = @audio:fast main+0x133dbe0 0x2a1503e4 0x14000004 reverb: the first echo line with the others
//! patch = @audio:fast main+0x133dc10 0x14000007 b:{combs} reverb: echo lines
//! patch = @audio:fast main+0x133bd74 0xf85e03ae b:{allpass} reverb: all-pass filters
//! patch = @audio:fast main+0x1381b80 0x1e2302a3 0x1e03c6a3 resampler: ucvtf s3,w21,#15
//! patch = @audio:fast main+0x1381b94 0x1e211863 0xd503201f resampler: no division
//! patch = @audio:fast main+0x1381d24 0x1e2302a0 0x1e03c6a0 resampler, more channels: ucvtf s0,w21,#15
//! patch = @audio:fast main+0x1381d30 0x1e281800 0xd503201f resampler, more channels: no division

.macro COMBS_DONE
    b       main_133e9a0
.endm
.macro COMBS_LINE
    bl      main_133a000
.endm
.macro COMBS_GAME
    b       main_133dc2c
.endm
.macro ALLPASS_DONE
    b       main_133bf38
.endm

    .include "reverb.inc"
