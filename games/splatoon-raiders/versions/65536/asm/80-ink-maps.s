// A lower density for the ink maps of large zones. Source of
// patches/80-ink-maps.ini: run scripts/o2n_cave.py on this file after a
// change.
//
// spl::paint::PaintTextureData::create (main+0x2b202c0) makes the ink maps
// of a zone at 8 texels per metre: seven textures of ceil(metres)*8 on a
// side, 2 or 4 bytes a texel. A zone 800 m wide asks for 6400x6400, about
// 940 MiB in all, which a 4 GB console does not have: the maps are left
// without memory and the game waits for ever on a black screen.
//
// Here the density depends on the longer side, so no map is wider than 2046:
//   up to 255 m    8 texels per metre (the game's own)
//   up to 511 m    4
//   up to 1023 m   2
//   longer         1
// A stage with the large map (main+0x2ab9720: 800x800 m) also makes two
// smaller sets, 200x200 m each (main+0x2af23ac, main+0x2b16f00), 57 MiB a
// set. While the large map is there, sets up to 255 m get 4 per metre too.
// The base camp has no large map and keeps its 8.
// main+0x2b236a0, which adds up the memory these maps need, gets the same
// rule. The other code takes the size of the maps from the textures, or uses
// 8 per metre only as a ratio that cancels out.
//
// The game counts painted texels with GPU sample counters and turns them
// into points and square metres with fixed factors. The two places where it
// does get the factor for the map's real density: a texel at 2 per metre
// stands for (8/2)^2 = 16 of the game's.

// Adapted from bl3ff0/Ounce2NX-Splatoon-Raiders, 1.1.0.
//! base = 0x0
//! option = ink:adaptive on Ink maps: Adaptive density
//! option = ink:full off Ink maps: Original density
//! note = ink:adaptive Reduces memory on large islands. Check paint coverage and swimming.
//! note = ink:full Original ink maps may exceed available memory on large islands.
//! patch = @ink:adaptive main+0x2b20368 0x531d728b b:main+0x2b203b0 ink maps: density by the zone's size
//! patch = @ink:adaptive main+0x2b203b0 0xd503201f 0xf001124d ink maps: the ink manager's page
//! patch = @ink:adaptive main+0x2b203b4 0xd503201f b:{e_make} ink maps: density by the zone's size
//! patch = @ink:adaptive main+0x2b2038c 0x531d72ea 0x1ac922ea ink maps: the same density for the height
//! patch = @ink:adaptive main+0x2b23700 0xaa098d4a b:main+0x2b04bd8 ink maps: memory asked for the same size
//! patch = @ink:adaptive main+0x2b04bd8 0xd503201f 0xf001132d ink maps: the ink manager's page
//! patch = @ink:adaptive main+0x2b04bdc 0xd503201f b:{e_size} ink maps: memory asked for the same size
//! patch = @ink:adaptive main+0x2aea028 0x979b8542 bl:{e_record} painted points: a texel's real area
//! patch = @ink:adaptive main+0x2b04c28 0xbd401ae0 b:main+0x2b04bd0 painted area: a texel's real area
//! patch = @ink:adaptive main+0x2b04bd0 0xd503201f 0xf0011328 painted area: the ink manager's page
//! patch = @ink:adaptive main+0x2b04bd4 0xd503201f b:{e_area} painted area: a texel's real area

        .text

// w20 = ceil(x) metres, s1 = y metres, x13 = the page of the ink manager's
// pointer. Gives w9 = shift, w11 = width. w9 stays for the height at
// main+0x2b2038c. x30 is on the stack already, here and in e_size.
e_make:
        fcvtps  w12, s1
        cmp     w12, w20
        csel    w12, w12, w20, gt
        bl      shift
        mov     w9, w12
        lsl     w11, w20, w9
        b       main_2b2036c

// w8 = ceil(x), w9 = ceil(y) metres, x13 as above. Gives x8 = {x, y},
// x10 = {w, h}.
e_size:
        cmp     w8, w9
        csel    w12, w8, w9, gt
        bl      shift
        orr     x8, x8, x9, lsl #32
        lsl     x10, x8, x12
        b       main_2b23708

// w12 = the longer side in metres -> the shift from metres to texels. The
// large map's size is at +1840 of the object at +24 of the manager's +1912:
// two floats, which compare as whole numbers.
shift:
        orr     w12, w12, #0xff
        clz     w12, w12
        subs    w12, w12, #21
        csel    w12, w12, wzr, gt
        cmp     w12, #3
        b.ne    3f
        ldr     x13, [x13, #0x450]
        cbz     x13, 3f
        ldr     x13, [x13, #1912]
        cbz     x13, 3f
        ldr     x13, [x13, #24]
        cbz     x13, 3f
        ldr     w14, [x13, #1844]
        ldr     w13, [x13, #1840]
        cmp     w13, w14
        csel    w13, w13, w14, gt
        mov     w14, #0x437f0000
        cmp     w13, w14
        cset    w14, gt
        sub     w12, w12, w14
3:      ret

// x0 = a new counter record (its area per texel at +80, never 0), x19 = the
// painter (its maps at +1728: width at +1784, metres at +3080).
e_record:
        ldr     x8, [x19, #1728]
        cbz     x8, 1f
        ldrh    w9, [x8, #1784]
        ldrh    w10, [x8, #3080]
        udiv    w9, w9, w10
        cbz     w9, 1f
        clz     w9, w9
        subs    w9, w9, #28
        b.le    1f
        ldr     w10, [x0, #80]
        add     w10, w10, w9, lsl #24
        str     w10, [x0, #80]
1:      b       main_11cb530

// x23 = a unit (its area per texel at +24), x8 = the page of the ink
// manager's pointer. Gives s0.
e_area:
        ldr     w10, [x23, #24]
        ldr     x8, [x8, #0x450]
        cbz     x8, 2f
        ldr     x8, [x8, #1912]
        cbz     x8, 2f
        ldr     x8, [x8, #24]
        cbz     x8, 2f
        ldr     x8, [x8, #1816]
        cbz     x8, 2f
        ldr     x8, [x8, #1728]
        cbz     x8, 2f
        ldrh    w9, [x8, #1784]
        ldrh    w11, [x8, #3080]
        udiv    w9, w9, w11
        cbz     w9, 2f
        clz     w9, w9
        subs    w9, w9, #28
        b.le    2f
        cbz     w10, 2f
        add     w10, w10, w9, lsl #24
2:      fmov    s0, w10
        b       main_2b04c2c
