// Pokopia: events and contests go by the console's date, or the one chosen in
// the settings runs now (patches/93-event.ini). The code is
// games/pokopia/asm/event.inc, the same for every version; here are its places
// in this one. Source of patches/94-event-dates.ini: run scripts/o2n_cave.py on
// this file after a change to either.
//
// The game takes the network's clock to see whether an event's first day has
// passed, and whether 2026 is over (the New Year's fireworks), so none of them
// opens on a console that has never been online. The first patch gives that
// function (main+0x1271080) the console's own clock, the one the game's calendar
// goes by.
//
// The events (table 0xa0, ids 1 to 10) are judged in main+0x54e3a0, 0x55012c
// and 0x55035c, the contests (table 0xbe, ids 1 and 2) in 0x551ea0, 0x5520d0,
// 0x552c18 and 0x553008. main+0x4dcc60 and 0x4dca24 count the days left.
//! base = 0xa90
//! option = event:delibird1 off Event: Delibird's Gift Swap, part 1
//! option = event:delibird2 off Event: Delibird's Gift Swap, part 2
//! option = event:swirlix off Event: Swirlix
//! note = event:delibird1 On now, usually 11 to 26 December
//! note = event:delibird2 On now, usually 26 December to 10 January
//! note = event:swirlix On now, usually 31 January to 15 February
//! patch = @event:delibird1 cave+0xa88 0x0 0x000c000c event: 12 December
//! patch = @event:delibird2 cave+0xa88 0x0 0x001b000c event: 27 December
//! patch = @event:swirlix cave+0xa88 0x0 0x00010002 event: 1 February
//! patch = main+0x12710a4 0x94586e7b 0x94586e7f events: the console's clock
//! patch = main+0x554f38 0x94347052 bl:{first_day} events: has the first day passed
//! patch = main+0x54e430 0x97ef52f3 bl:{today} events: which are on
//! patch = main+0x5501dc 0x97ef4b88 bl:{today} events: is one on
//! patch = main+0x5503d4 0x97ef4b0a bl:{today} events: is one on, over New Year
//! patch = main+0x54e7c8 0xeb080128 bl:{last_visit} events: start over
//! patch = main+0x4dcdc8 0x97f1188d bl:{today} events: days left
//! patch = main+0x551ee0 0x97ef4447 bl:{today} contests: which is on
//! patch = main+0x5521f0 0x97ef4383 bl:{today} contests: the year's first run
//! patch = main+0x55231c 0x97ef4338 bl:{today} contests: the year's second run
//! patch = main+0x552d50 0x97ef40ab bl:{today} contests: is one on, first run
//! patch = main+0x552e8c 0x97ef405c bl:{today} contests: is one on, second run
//! patch = main+0x553174 0x97ef3fa2 bl:{today} contests: day of the record
//! patch = main+0x4dcb94 0x97f1191a bl:{today} contests: days left

    .set    CHOICE, . - 8           // cave+0xa88

.macro GAME_DATE
    bl      main_122ffc
.endm
.macro FIRST_DATE
    bl      main_1271080
.endm

    .include "event.inc"
