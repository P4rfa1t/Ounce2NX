// UE divides Min/MaxScreenPercentage by 100 before selecting the
// heuristic fraction at +3650aa4. It clamps the cached value again
// in both readers, including the view array writer at +3657804.
// All three callers saved LR and d8. Keep s1 (old fraction) and NZCV.
//! base = 0x90
//! option = ue_limit on Use selected scene size
//! note = ue_limit Follow the live render size up to the output target. Disable for UE dynamic resolution.
//! patch = @ue_limit main+0x3650aa4 0x1e204d20 bl:{limit} UE scene fraction
//! scene_size = cave+0x0 0x0 0x0 live.lo live size pointer low
//! scene_size = cave+0x4 0x0 0x0 live.hi live size pointer high
//! patch = @ue_limit main+0x3655d5c 0x1e211800 bl:{reader} Current scene fraction
//! patch = @ue_limit main+0x36577d4 0x1e211800 bl:{reader} Per-view scene fraction
//! patch = @ue_limit main+0x3655dd0 0x1e211800 bl:{upper} Scene fraction upper bound
//! patch = @ue_limit main+0x365770c 0x1e211800 bl:{upper} View fraction upper bound
limit:
    fcsel s0, s9, s0, mi
    b live
reader:
    fdiv s0, s0, s1
live:
    ldr x8, .-0x9c
    cbz x8, resume
    ldar x8, [x8]
    cbz w8, resume
    ucvtf s0, w8
    ldr w8, .-0xa8
    cbnz w8, have_width
    mov w8, #1920
have_width:
    ucvtf s2, w8
    fdiv s0, s0, s2
    fmov s2, #0.25
    fmax s0, s0, s2
    fmov s2, #1.0
    fmin s0, s0, s2
    // Both readers take min(s8, s0) next. Supply the same live sample.
    fmov s8, s0
resume:
    ret
upper:
    // Keep the allocation ceiling stable across live size changes.
    fdiv s0, s0, s1
    ldr x8, .-0xe0
    cbz x8, resume
    ldar x8, [x8]
    cbz w8, resume
    fmov s0, #1.0
    ret
