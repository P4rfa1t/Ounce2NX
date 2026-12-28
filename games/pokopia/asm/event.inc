// Pokopia: the day the game's events and contests go by. Each has its days in
// the game's data, and the game compares them with its own calendar, the year
// left out. With an event chosen in the settings (`choice`, outside this code,
// 0 for none), the event code gets a day of that event instead, at noon: the
// event is on, all others are off, and the days it shows as left fit. The rest
// of the game keeps the real date.
//
// - today: the date for the event code. x1: where it goes, 16 bits each for
//   year, month, day, hour, minute, second.
// - first_day: the date for the check whether an event's first day ever has
//   passed. Most events stay closed until then; the save remembers it. x0:
//   where it goes, w0: 1 with a date. The first ones in January and February
//   are those of 2027, so a chosen event counts from there.
// - last_visit: an event starts over when the last visit to any event is longer
//   ago than the event lasts. x9: now, x8: the last visit. Below: not yet. A
//   chosen event has no end, so it never starts over and keeps its progress.
//
// The file that includes this one defines CHOICE, the place of the choice, and
// the game's own functions as GAME_DATE and FIRST_DATE.

    .set    YEAR, 2027
    .set    NOON, 12

    .global today
today:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x1, [sp, #16]
    GAME_DATE
    ldr     x1, [sp, #16]
    ldp     x29, x30, [sp], #32
put:                                // the chosen day to x1
    ldr     w8, CHOICE
    cbz     w8, 1f
    stur    w8, [x1, #2]            // month and day
    mov     w8, #NOON
    strh    w8, [x1, #6]
    str     wzr, [x1, #8]           // minute and second
1:  ret

    .global first_day
first_day:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x0, [sp, #16]
    FIRST_DATE
    ldr     x1, [sp, #16]
    ldp     x29, x30, [sp], #32
    ldr     w8, CHOICE
    cbz     w8, 1b
    mov     w8, #YEAR
    strh    w8, [x1]
    mov     w0, #1
    b       put

    .global last_visit
last_visit:
    subs    x8, x9, x8
    ldr     w10, CHOICE
    cbz     w10, 2f
    cmp     xzr, x10                // below, whatever the time
2:  ret
