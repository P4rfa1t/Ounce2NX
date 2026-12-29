// Pokopia: events and contests go by the console's date, or the one chosen in
// the settings runs now (patches/93-event.ini). The code is
// games/pokopia/asm/event.inc, the same for every version; here are its places
// in this one. Source of patches/94-event-dates.ini: run scripts/o2n_cave.py on
// this file after a change to either.
//
// The game takes the network's clock to see whether an event's first day has
// passed, so most of them never open on a console that has never been online.
// The first patch gives that function (main+0x112af50) the console's own clock,
// the one the game's calendar goes by.
//
// The events (table 0x8f, ids 1 to 7) are judged in main+0x4eb500 and 0x4ed09c,
// the contests (ids 1 and 2) in 0x4ee360, 0x4ee590, 0x4ef0d4 and 0x4ef4b8.
// main+0x487f00 and 0x487cc4 count the days left.
//! base = 0xa90
//! patch = main+0x112af74 0x94586e67 0x94586e6b events: the console's clock
//! patch = main+0x4f1398 0x9430e6ee bl:{first_day} events: has the first day passed
//! patch = main+0x4eb590 0x97f0a41b bl:{today} events: which are on
//! patch = main+0x4ed13c 0x97f09d30 bl:{today} events: is one on
//! patch = main+0x4eb8d4 0xeb080128 bl:{last_visit} events: start over
//! patch = main+0x488068 0x97f23165 bl:{today} events: days left
//! patch = main+0x4ee3a0 0x97f09897 bl:{today} contests: which is on
//! patch = main+0x4ee6b0 0x97f097d3 bl:{today} contests: the year's first run
//! patch = main+0x4ee7dc 0x97f09788 bl:{today} contests: the year's second run
//! patch = main+0x4ef200 0x97f094ff bl:{today} contests: is one on, first run
//! patch = main+0x4ef33c 0x97f094b0 bl:{today} contests: is one on, second run
//! patch = main+0x4ef624 0x97f093f6 bl:{today} contests: day of the record
//! patch = main+0x487e34 0x97f231f2 bl:{today} contests: days left

    .set    CHOICE, . - 8           // cave+0xa88

.macro GAME_DATE
    bl      main_1145fc
.endm
.macro FIRST_DATE
    bl      main_112af50
.endm

    .include "event.inc"
