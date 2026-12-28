// Pokopia: longer pauses while the item icons load. For the places see the
// file that includes this one.
//
// After a start a job of the game gets the icons of all items the player has,
// 16 at a time. It asks for each of the 16 whether its data has arrived, pauses
// for 0.1 ms and asks again, until all are there. Asking takes about as long as
// the pause, so for the first minute of play the job kept a third of a core
// busy, 8 to 12 ms a frame, at the priority of the threads a frame waits for.
//
// Here each pause is an eighth longer than the one before, from 0.1 ms up to
// 2 ms: a batch that is there quickly is noticed as quickly as before, and one
// that takes long is noticed at most a ninth of its time later, never more
// than 2 ms.
    .text
    .p2align 4
// The start of a batch, instead of a branch to the loop. [sp] is not used by
// the game's function.
icons_start:
    ICONS_NS w8, 100000
    str     w8, [sp]
    ICONS_LOOP
// The pause between two looks at the batch.
icons_pause:
    ldr     w0, [sp]
    ICONS_NS w9, 2000000
    add     w8, w0, w0, lsr #3
    cmp     w8, w9
    csel    w8, w8, w9, lo
    str     w8, [sp]
    ICONS_SLEEP
