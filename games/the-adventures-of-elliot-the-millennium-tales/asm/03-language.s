// Unlock Simplified Chinese (6), Traditional Chinese (7) and Korean (8)
// natively in the global build:
// 1. Hook StartupPicker (main+0x42c38c8) so zh-Hans/zh-CN -> 6, zh-Hant/zh-TW -> 7,
//    and ko -> 8 are detected from the console / settings.ini language.
// 2. Hook Options language list builder (main+0x424597c) to append 6, 7, 8
//    (deduplicated) into the in-game Options language array [x19, #0xf0].
// Uses one unused udf #0 padding slot at main+0x48001b8 to relay to
// TArray::ResizeGrow (main+0x26e20), keeping every branch within +/-128 MiB.
//! base = 0xc0
//! patch = main+0x48001b8 0x00000000 b:main+0x26e20 Relay to TArray::ResizeGrow
//! patch = main+0x42c38c8 0x1a9f1513 b:{startup_pick_cjk} Detect zh-CN/zh-TW/ko in StartupPicker
//! patch = main+0x424597c 0xb9410a60 b:{options_add_cjk} Append zh-CN/zh-TW/ko (6,7,8) to Options

startup_pick_cjk:
    b.ne pick_es
    mov w19, #1
    ldr x8, [sp]
    cbz x8, pick_done
    ldr w9, [sp, #8]
    cmp w9, #3
    b.lt pick_done
    ldrh w10, [x8, #0]
    ldrh w11, [x8, #2]
    orr w10, w10, #0x20
    orr w11, w11, #0x20
    cmp w10, #0x6b
    b.ne check_zh
    cmp w11, #0x6f
    b.ne pick_done
    mov w19, #8
    b pick_done
check_zh:
    cmp w10, #0x7a
    b.ne pick_done
    cmp w11, #0x68
    b.ne pick_done
    mov w19, #6
    cmp w9, #6
    b.lt pick_done
    ldrh w10, [x8, #6]
    ldrh w11, [x8, #8]
    orr w10, w10, #0x20
    orr w11, w11, #0x20
    cmp w10, #0x74
    b.ne check_hant
    cmp w11, #0x77
    b.ne pick_done
    mov w19, #7
    b pick_done
check_hant:
    cmp w9, #8
    b.lt pick_done
    ldrh w10, [x8, #12]
    orr w10, w10, #0x20
    cmp w10, #0x74
    b.ne pick_done
    mov w19, #7
    b pick_done
pick_es:
    mov w19, #5
pick_done:
    b main_42c38cc

options_add_cjk:
    stp x29, x30, [sp, #-0x20]!
    mov x29, sp
    str x25, [sp, #0x10]
    mov w25, #6
opt_loop:
    ldr w0, [x19, #0xf8]
    ldr x8, [x19, #0xf0]
    sxtw x9, w0
    cbz w0, opt_append
    mov x10, xzr
opt_scan:
    ldrb w11, [x8, x10]
    cmp w11, w25
    b.eq opt_next
    add x10, x10, #1
    cmp x9, x10
    b.ne opt_scan
opt_append:
    ldr w10, [x21]
    cmp w0, w10
    b.ne opt_store
    mov w0, #0x101
    mov x1, x20
    mov x2, x21
    bl main_48001b8
    ldr x8, [x20]
    sxtw x9, w0
opt_store:
    add w10, w0, #1
    str w10, [x19, #0xf8]
    strb w25, [x8, x9]
opt_next:
    add w25, w25, #1
    cmp w25, #9
    b.lo opt_loop
    ldr x25, [sp, #0x10]
    ldp x29, x30, [sp], #0x20
    ldr w0, [x19, #0x108]
    b main_4245980
