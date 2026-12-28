// Pokopia: data the next steps need is fetched ahead. The code is
// games/pokopia/asm/lookahead.inc, the same for every version; here are its
// places in this one. Source of patches/92-lookahead.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x3c20
//! patch = main+0x1284be0 0xd503237f b:{run_items} look ahead: items of the helper threads
//! patch = main+0x9ce10c 0xd503237f b:{models_ahead} look ahead: models of placed objects
//! patch = main+0x9cbeec 0x91078273 b:{places_a} look ahead: placed objects, first pass
//! patch = main+0x9cbfec 0x91078273 b:{places_b} look ahead: placed objects, second pass
//! patch = main+0x9cc1e0 0x910782d6 b:{places_c} look ahead: placed objects without a model
//! patch = main+0x9cd520 0x910482f7 b:{places_d} look ahead: small objects, their work
//! patch = main+0x9cdf60 0x91048273 b:{places_e} look ahead: small objects, after it
//! patch = main+0x9cdd90 0xf8747b17 b:{placed_ahead} look ahead: list of objects to draw
//! patch = main+0x115a414 0x97ffd19b bl:{lists_ahead} look ahead: lists of characters
//! patch = main+0x114eba8 0xf8697914 b:{characters_ahead} look ahead: characters of a list
//! patch = main+0x151454 0x92407c69 b:{store_pieces} look ahead: pieces of a new store
//! patch = main+0x5949e8 0x97f0afb1 bl:{entry_ahead} look ahead: objects of an area

.macro MODELS_PASS
    b       main_9ce110
.endm
.macro LISTS_UPDATE
    b       main_114ea80
.endm
.macro CHARACTERS_NEXT
    b       main_114ebac
.endm
.macro ENTRY_CALL
    b       main_1c08ac
.endm
.macro PLACED_NEXT
    b       main_9cdd94
.endm

    .include "lookahead.inc"

.macro GOTO to
    b       main_\to
.endm
    PLACES places_a, x19, x21, "GOTO 9cbf08", "GOTO 9cbf18", near
    PLACES places_b, x19, x20, "GOTO 9cc008", "GOTO 9cc024", near
    PLACES places_c, x22, x24, "GOTO 9cc1fc", "GOTO 9cc278"
    SMALL_PLACES places_d, x23, x24, w8, 0, w25, 0, , "GOTO 9cd53c", "GOTO 9cd54c", x21
    SMALL_PLACES places_e, x19, x22, w8, 84, w23, 80, 144, "GOTO 9cdf78", "GOTO 9cdf94"
    PLACED_AHEAD x23, x24, x20
