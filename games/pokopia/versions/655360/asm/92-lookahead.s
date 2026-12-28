// Pokopia: data the next steps need is fetched ahead. The code is
// games/pokopia/asm/lookahead.inc, the same for every version; here are its
// places in this one. Source of patches/92-lookahead.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x3c20
//! patch = main+0x113e940 0xd503237f b:{run_items} look ahead: items of the helper threads
//! patch = main+0x90ba04 0xd503237f b:{models_ahead} look ahead: models of placed objects
//! patch = main+0x909c00 0x91078273 b:{places_a} look ahead: placed objects, first pass
//! patch = main+0x909d0c 0x91078273 b:{places_b} look ahead: placed objects, second pass
//! patch = main+0x909e60 0x91078318 b:{places_c} look ahead: placed objects without a model
//! patch = main+0x90aec0 0x910482d6 b:{places_d} look ahead: small objects, their work
//! patch = main+0x90b840 0xf1000739 b:{places_e} look ahead: small objects, after it
//! patch = main+0x90b6b0 0xf87a7b7c b:{placed_ahead} look ahead: list of objects to draw
//! patch = main+0x103af14 0x97ffd2b3 bl:{lists_ahead} look ahead: lists of characters
//! patch = main+0x102fb08 0xf8697914 b:{characters_ahead} look ahead: characters of a list
//! patch = main+0x13ec14 0x92407c69 b:{store_pieces} look ahead: pieces of a new store
//! patch = main+0x530448 0x97f1eef1 bl:{entry_ahead} look ahead: objects of an area

.macro MODELS_PASS
    b       main_90ba08
.endm
.macro LISTS_UPDATE
    b       main_102f9e0
.endm
.macro CHARACTERS_NEXT
    b       main_102fb0c
.endm
.macro ENTRY_CALL
    b       main_1ac00c
.endm
.macro PLACED_NEXT
    b       main_90b6b4
.endm

    .include "lookahead.inc"

.macro GOTO to
    b       main_\to
.endm
    PLACES places_a, x19, x20, "GOTO 909c1c", "GOTO 909c54", near
    PLACES places_b, x19, x20, "GOTO 909d28", "GOTO 909d44", near
    PLACES places_c, x24, x27, "GOTO 909e7c", "GOTO 909f34"
    SMALL_PLACES places_d, x22, x23, w8, 0, #0xe7c, 0, , "GOTO 90aedc", "GOTO 90aeec", x21
    SMALL_PLACES places_e, x24, x25, w23, -188, #0xe7c, -192, -128, "GOTO 90b858", "GOTO 90b950"
    PLACED_AHEAD x28, x27, x26
