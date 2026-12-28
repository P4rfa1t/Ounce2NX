// Pokopia: three walks through long tables that the game makes every frame,
// made only as far as something comes of them. For the places see the file
// that includes this one.
    .text
    .p2align 4
// The game counts the used ones of its 10,000 placed objects in every frame,
// which reads two cache lines of each, over 1 MiB in all. The count is read in
// one place only, a check it makes twice a second. So the frame's call is left
// out, and the check counts right before it reads. x8 = the game's root
// object, as in the check.
    .global count_read
count_read:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x8, [sp, #16]
    WALKS_OBJECTS x0, x8
    WALKS_COUNT
    ldr     x8, [sp, #16]
    WALKS_COUNT_FIELD w9
    WALKS_COUNT_READ
    ldp     x29, x30, [sp], #32
    ret

// The game clears a table of 15,000 entries of 16 bytes every frame, though
// nearly all are clear already. Here four entries are looked at together, and
// only a group with a used entry is cleared, in the way the game does it.
// x23 = the table, x9 = the second half of a clear entry, whose first half is
// 0. x23 and the caller-saved registers are free at the end.
    .p2align 4
    .global table_clear
table_clear:
    add     x8, x23, #58, lsl #12           // 15,000 entries of 16 bytes
    add     x8, x8, #2432
    fmov    d4, xzr
    mov     v4.d[1], x9
1:  ldp     q0, q1, [x23]
    ldp     q2, q3, [x23, #32]
    eor     v0.16b, v0.16b, v4.16b
    eor     v1.16b, v1.16b, v4.16b
    eor     v2.16b, v2.16b, v4.16b
    eor     v3.16b, v3.16b, v4.16b
    orr     v0.16b, v0.16b, v1.16b
    orr     v2.16b, v2.16b, v3.16b
    orr     v0.16b, v0.16b, v2.16b
    umaxp   v0.4s, v0.4s, v0.4s
    fmov    x10, d0
    cbnz    x10, 3f
2:  add     x23, x23, #64
    cmp     x23, x8
    b.ne    1b
    WALKS_TABLE_DONE
3:  mov     w11, #4
4:  ldr     x10, [x23]
    cbz     x10, 5f
    ldr     x10, [x10, #40]
    str     wzr, [x10, #20]
5:  stp     xzr, x9, [x23], #16
    subs    w11, w11, #1
    b.ne    4b
    sub     x23, x23, #64
    b       2b

    .if     WALKS_IDS
// For each character in view the game goes through a table of 458 entries for
// those with the character's number. It tests an entry's kind and state first
// and the number, which hardly ever fits, last. Here the number comes first,
// two entries at a time; one that fits gets the game's tests. x9 = the first
// entry's state, x0 = the character, w12 = the kinds left out, one bit each,
// w8 = the bit to add. The caller-saved registers are free at the end.
    .macro  WALKS_ID_ENTRY at
    ldurh   w14, [x9, #(\at - 8)]
    cmp     w14, w15
    b.ne    9f
    ldrb    w13, [x9, #(\at - 42)]
    mov     w11, #1
    cmp     w13, #14
    lsl     w13, w11, w13
    and     w13, w13, w12
    ccmp    w13, #0, #4, ls
    b.ne    9f
    ldr     w13, [x9, #\at]
    tbnz    w13, #3, 9f
    and     w13, w13, #~2
    orr     w13, w13, w8
    str     w13, [x9, #\at]
9:
    .endm
    .p2align 4
    .global ids_find
ids_find:
    ldrh    w15, [x0, #4940]
    mov     w10, #458
1:  ldurh   w14, [x9, #-8]
    ldrh    w13, [x9, #200]
    cmp     w14, w15
    ccmp    w13, w15, #4, ne
    b.eq    3f
2:  subs    w10, w10, #2
    add     x9, x9, #416
    b.ne    1b
    WALKS_IDS_DONE
3:  WALKS_ID_ENTRY 0
    WALKS_ID_ENTRY 208
    b       2b
    .endif
