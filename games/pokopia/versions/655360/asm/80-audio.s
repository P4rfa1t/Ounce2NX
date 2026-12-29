// Pokopia: faster forms of the sound engine's two float filters. The code is
// games/pokopia/asm/filters.inc, the same for every version; here are its
// places in this one. Source of patches/80-audio.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//
// It also patches the two limiters (main+0x122f3a0 and main+0x1230180). A
// limiter holds the lowest gain of the next samples and searches all of them
// again when that one is used up. Of equal gains the game takes the first, so
// in silence, where all are equal, it searches for every sample. The patches
// take the last. The lowest gain is the same number, so the sound is the same
// to the bit.

//! base = 0x2950
//! option = audio:game off Sound processing: Game's code
//! option = audio:fast on Sound processing: Faster
//! patch = @audio:fast main+0x120ec24 0xbc424d00 b:{bq_mono} one-channel filter
//! patch = @audio:fast main+0x120f264 0x91009008 b:{bq_multi} interleaved filter
//! patch = @audio:fast main+0x122f7dc 0x5400096d 0x5400096b limiter 1: the last of equal gains
//! patch = @audio:fast main+0x122f8c0 0x1a93c14a 0x1a93a14a limiter 1: the last of equal gains
//! patch = @audio:fast main+0x122f8e4 0x1a8ac173 0x1a8aa173 limiter 1: the last of equal gains
//! patch = @audio:fast main+0x122f93c 0x1a93c113 0x1a93a113 limiter 1: the last of equal gains
//! patch = @audio:fast main+0x12305f8 0x5400094d 0x5400094b limiter 2: the last of equal gains
//! patch = @audio:fast main+0x12306d8 0x1a93c14a 0x1a93a14a limiter 2: the last of equal gains
//! patch = @audio:fast main+0x12306fc 0x1a8ac173 0x1a8aa173 limiter 2: the last of equal gains
//! patch = @audio:fast main+0x1230780 0x1a93c113 0x1a93a113 limiter 2: the last of equal gains

.macro MULTI_GAME
    b       main_120f268
.endm

    .include "filters.inc"
