/*
 * The jump into the settings app and back (hbnro_launch.c).
 *
 * o2n_hbnro_enter(entries, entry, stack_top, back): never returns.
 *
 * An NRO's entry, the homebrew ABI (libnx's switch_crt0.s): x0 = its loader
 * config entries, x1 = -1 (a loaded NRO; anything else with x0 != 0 is an
 * exception entry), lr = the address its exit returns to. It returns there
 * through __nx_exit with w0 = its result and sp as it was at the entry, and
 * saves no register on the way: everything else is reloaded from memory.
 * The stack starts at stack_top, the main thread's stack's top, both for
 * the NRO and for back(result) after it.
 */

    .section .text.o2n_hbnro_enter, "ax", %progbits
    .global o2n_hbnro_enter
    .type   o2n_hbnro_enter, %function
    .align  2
o2n_hbnro_enter:
    adrp    x9, o2n_hbnro_return
    add     x9, x9, #:lo12:o2n_hbnro_return
    stp     x2, x3, [x9]
    mov     sp, x2
    mov     x29, #0
    mov     x16, x1
    mov     x1, #-1
    blr     x16

    /* Back from the NRO: w0 is its result. */
    adrp    x9, o2n_hbnro_return
    add     x9, x9, #:lo12:o2n_hbnro_return
    ldp     x2, x3, [x9]
    mov     sp, x2
    mov     x29, #0
    mov     x30, #0
    br      x3
    .size   o2n_hbnro_enter, . - o2n_hbnro_enter

    /* The stack top and back(), kept here across the NRO. */
    .section .bss.o2n_hbnro_return, "aw", %nobits
    .align  3
o2n_hbnro_return:
    .space  16
