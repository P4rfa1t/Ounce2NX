// Mewgenics: SDL's command buffers keep their pools.
// Source of patches/70-command-pools.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// SDL's NVN backend gives every command buffer (main+0xc3c500, 0x19c0
// bytes) three memory pools of its own: 2 MiB of command memory (record at
// +0x1e0), 8 MiB of uniform data (+0x608, its buffer at +0x720) and 2 MiB
// of vertex data (+0x778, its buffer at +0x890). main+0xc3d5b0 makes each:
// aligned memory, zeroed whole, then nvnMemoryPoolInitialize. The game takes
// one command buffer a frame, and SDL destroys it (main+0xc3dec0) once its
// fence has passed, which finalizes the three pools and frees their memory.
// So every frame zeroed 12 MiB and made three pools again, and while the
// game loads, with memory full, each new pool waited for GPU memory.
//
// Here the destroy keeps the three pools in a short list at the end of
// SDL's renderer (allocated at main+0xc35448, made larger for it), and the
// next command buffer takes them from there. Only its two buffers are made
// again, on the kept pools: SDL's buffer maker (main+0xc3fcc0) skips the
// pool when its record already holds one. The GPU has passed the fence of a
// destroyed command buffer, and SDL writes the command, uniform and vertex
// data before the GPU reads them, so the zeroes are not missed.
//
// A pool record is 0x118 bytes: the NVNmemoryPool, then its memory at
// +0x100, its size at +0x108 and a byte at +0x110 that is 1 while the pool
// is made. A record may move: the runtime finds a pool by the slot number
// its NVNmemoryPool holds, the command memory by its CPU address, and the
// buffers are made again on the record's new place. The list has 3 slots
// of 0x360 bytes from the renderer's +0x9e90: a state word (0 empty, 1
// being copied, 2 holds pools) and the three records at +0x10, +0x128 and
// +0x240. A slot changes state with an exclusive load and store, so two
// threads never copy into or out of one slot at once. A slot is never
// waited for: one being copied counts as taken.
//
// The list never holds more pools than the game had at once before: pools
// are made only when the list is empty and kept only while a slot is free.

//! base = 0xc0
//! patch = main+0xc35448 0x5293d101 0x52951601 renderer: room for the kept pools
//! patch = main+0xc3c5bc 0x940003fd bl:{pools_take} command buffer: pools from the list
//! patch = main+0xc3fcf4 0x97fff62f bl:{pools_made} buffer: a kept pool stays
//! patch = main+0xc3dec0 0xd503237f b:{pools_keep} command buffer destroy: keep pools
    .text
    .global pools_keep
    .global pools_take
    .global pools_made

    .equ    REC, 0x118              // a pool record
    .equ    MADE, 0x110             // its byte: 1 while the pool is made
    .equ    MEM, 0x100              // its memory
    .equ    CMD, 0x1e0              // the command buffer's three records
    .equ    UNI, 0x608
    .equ    VTX, 0x778
    .equ    RENDERER, 0x110         // the command buffer's renderer
    .equ    LIST_HI, 0x9000         // the list: the renderer's +0x9e90
    .equ    LIST_LO, 0xe90
    .equ    SLOT, 0x360
    .equ    SLOTS, 3

// One record, 35 words, from \from to \to: both advance past it. \n and \t
// are borrowed.
.macro COPYREC from, to, n, t
    mov     \n, #(REC / 8)
.Lcopy\@:
    ldr     \t, [\from], #8
    str     \t, [\to], #8
    subs    \n, \n, #1
    b.ne    .Lcopy\@
.endm

// main+0xc3dec0, the destroy's first word (pacibsp, which the Cortex-A57
// runs as a no-op), x0 the command buffer: with all three pools made and a
// slot free, the pools go to the slot, and the destroy finds no pool and no
// memory of theirs to free. Only x9-x15 and the flags are used.
    .p2align 4
pools_keep:
    ldrb    w9, [x0, #(CMD + MADE)]
    ldrb    w10, [x0, #(UNI + MADE)]
    ldrb    w11, [x0, #(VTX + MADE)]
    and     w9, w9, w10
    and     w9, w9, w11
    cbz     w9, 9f                  // not all three made
    ldr     x12, [x0, #RENDERER]
    add     x12, x12, #LIST_HI
    add     x12, x12, #LIST_LO
    mov     w13, #SLOTS
1:  ldaxr   w14, [x12]
    cbnz    w14, 2f                 // not empty
    mov     w14, #1
    stxr    w15, w14, [x12]
    cbnz    w15, 1b                 // the reservation was lost: again
    b       3f
2:  clrex
    add     x12, x12, #SLOT
    subs    w13, w13, #1
    b.ne    1b
    b       9f                      // no slot free: the destroy frees them
3:  add     x9, x0, #CMD
    add     x10, x12, #0x10
    COPYREC x9, x10, w11, x14
    add     x9, x0, #UNI
    COPYREC x9, x10, w11, x14       // x10 went on to the slot's +0x128
    add     x9, x0, #VTX
    COPYREC x9, x10, w11, x14       // and to its +0x240
    strb    wzr, [x0, #(CMD + MADE)]
    str     xzr, [x0, #(CMD + MEM)]
    strb    wzr, [x0, #(UNI + MADE)]
    str     xzr, [x0, #(UNI + MEM)]
    strb    wzr, [x0, #(VTX + MADE)]
    str     xzr, [x0, #(VTX + MEM)]
    mov     w14, #2
    stlr    w14, [x12]              // the slot holds them
9:  b       main_c3dec4             // the destroy, after its first word

// main+0xc3c5bc, the call that makes a new command buffer's command memory
// pool (x0 the renderer, x1 the record at the buffer's +0x1e0, w2 the size,
// w3 the flags; 1 back when made): a slot that holds pools gives all three
// records to the new buffer, else the pool is made as before.
    .p2align 4
pools_take:
    add     x12, x0, #LIST_HI
    add     x12, x12, #LIST_LO
    mov     w13, #SLOTS
1:  ldaxr   w14, [x12]
    cmp     w14, #2
    b.ne    2f                      // holds none
    mov     w14, #1
    stxr    w15, w14, [x12]
    cbnz    w15, 1b
    b       3f
2:  clrex
    add     x12, x12, #SLOT
    subs    w13, w13, #1
    b.ne    1b
    b       main_c3d5b0             // none kept: a new pool
3:  add     x9, x12, #0x10
    mov     x10, x1
    COPYREC x9, x10, w11, x14
    add     x10, x1, #(UNI - CMD)
    COPYREC x9, x10, w11, x14
    add     x10, x1, #(VTX - CMD)
    COPYREC x9, x10, w11, x14
    stlr    wzr, [x12]              // the slot is empty again
    mov     w0, #1
    ret

// main+0xc3fcf4, the pool call of SDL's buffer maker (x1 the pool's
// record): a record that holds a pool, one taken from the list, keeps it,
// and the maker goes on to make the buffer on it.
    .p2align 4
pools_made:
    ldrb    w9, [x1, #MADE]
    cbz     w9, 1f
    mov     w0, #1
    ret
1:  b       main_c3d5b0
