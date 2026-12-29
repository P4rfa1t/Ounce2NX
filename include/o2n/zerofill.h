#pragma once

/*
 * Zero fills of lazy memory (o2n/commit.h). Freshly mapped memory reads zero
 * (the kernel fills new heap pages with 0 unless debug memory fill is on;
 * the lazy memory self-test checks it), so a zero fill need not touch a
 * chunk that was never mapped: it is mapped, already zero, when the game
 * first uses it. Games clear large buffers they then use only in part, and
 * with lazy memory every cleared chunk costs physical memory.
 *
 * The SDK's memset is hooked (o2n/hook.h) when its first instruction is
 * `cbz x2, ...` (nothing to do for 0 bytes). o2n_memset_entry (hook_asm.s)
 * sends fills of at least O2N_ZERO_FILL_MIN zero bytes, while the fill is
 * on, to o2n_zero_fill. Every other call, and the parts o2n_zero_fill must
 * write, go to o2n_memset_fill, a shorter memset than the SDK's. Runs on
 * game threads.
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t on;      /* 0x00 set once lazy memory passed its self-test */
    uint32_t zva;     /* 0x04 dc zva clears 64 bytes, and programs may use it */
    uint32_t hooked;  /* the SDK's memset leads here */
    uint32_t pad;
    uint64_t skipped; /* chunks left unmapped */
} O2nZeroFill;

static_assert(offsetof(O2nZeroFill, on) == 0x00, "hook_asm.s");
static_assert(offsetof(O2nZeroFill, zva) == 0x04, "hook_asm.s");

extern O2nZeroFill g_o2n_zero_fill;

/* hook_asm.s: cmp x2, #0x20, lsl #12 */
#define O2N_ZERO_FILL_MIN 0x20000u

/* True for `cbz x2, <anywhere>`, the first instruction the hook replaces. */
static inline bool o2n_zero_fill_entry_ok(uint32_t insn)
{
    return (insn & 0xFF00001Fu) == 0xB4000002u;
}

/* DCZID_EL0 of a CPU whose dc zva clears 64 bytes, with leave to use it. */
#define O2N_DCZID_64 4u

void o2n_memset_entry(void);
/* memset, for every size (hook_asm.s). */
void *o2n_memset_fill(void *dst, int c, size_t n);
/* A zero fill of n bytes at dst (from o2n_memset_entry). */
void *o2n_zero_fill(void *dst, int c, size_t n);
