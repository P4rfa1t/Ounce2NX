// Donkey Kong Bananza: the memory of its GPU memory pools starts on a 64 KiB
// boundary. Source of patches/90-pool-align.ini: run scripts/o2n_cave.py on
// this file after a change.
//
// RAM compression works in 64 KiB chunks and leaves out every chunk the GPU
// may read. The game keeps hundreds of pools of 256 KiB, each taken from its
// heap at 4 KiB alignment: such a pool reaches into a chunk at both ends,
// and the game's data beside it stays in RAM with it. On a boundary a pool
// of whole chunks shares none.
//
// main+0x178500 makes these pools: it takes the memory from a heap (x25,
// the call at main+0x178560: x0 the heap, x1 = x20 the size, w2 the
// alignment, below 0 to take it from the heap's end) and then makes the pool
// over it. From 64 KiB on the alignment is raised to 64 KiB here. A heap that
// has no such place is asked again as the game does.
//! base = 0xa80
//! patch = main+0x178560 0xd63f0100 b:{pool_memory} GPU memory pools: from 64 KiB on at a 64 KiB boundary
    .text
    .p2align 4
pool_memory:
    mov     w9, #0x10000
    cmp     x1, x9
    b.lo    as_is
    cmp     w2, #0
    cneg    w10, w2, lt
    cmp     w10, w9
    b.hs    as_is                   // at least that already
    stp     x8, x2, [sp, #-16]!
    cmp     w2, #0
    cneg    w2, w9, lt
    blr     x8
    ldp     x8, x2, [sp], #16
    cbnz    x0, out
    mov     x0, x25                 // no such place: as the game asks
    mov     x1, x20
as_is:
    blr     x8
out:
    b       main_178564
