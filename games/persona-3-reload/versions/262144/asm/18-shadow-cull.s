// Both direct paths compare radius^2 with distance^2 * LODScale^2
// * RadiusThreshold^2. The third selects Threshold or ThresholdRSM
// (+0x78daab0/+0x78daab4) via bit 7 at +0x2b93054. Clamp after
// selection so device profile writes cannot undo the floor.
//! base = 0x260
//! option = scull:game off Shadow caster radius: Game
//! option = scull:004 on Shadow caster radius: At least 0.04
//! note = scull:004 Cull more small or distant shadow casters. Shadows may disappear or pop in.
//! patch = @scull:004 main+0x2b50f80 0x1e230863 b:{square} Clamp before squaring
//! patch = @scull:004 main+0x2b51714 0xbd4ab103 b:{direct} Clamp threshold
//! patch = @scull:004 main+0x2b9305c 0xbd400100 b:{selected} Clamp selected threshold

.text
square:
    // s2 was consumed by fmadd and is replaced at the return PC.
    ldr s2, minimum
    fmaxnm s3, s3, s2
    fmul s3, s3, s3
    b main_2b50f84

direct:
    // The next instruction overwrites s1 with the view LOD scale.
    ldr s3, [x8, #0xab0]
    ldr s1, minimum
    fmaxnm s3, s3, s1
    b main_2b51718

selected:
    // +0x2b93064 overwrites s1 before use.
    ldr s0, [x8]
    ldr s1, minimum
    fmaxnm s0, s0, s1
    b main_2b93060

minimum:
    .float 0.04
