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
 * does that test itself and sends fills of at least O2N_ZERO_FILL_MIN zero
 * bytes, while the fill is on, to o2n_zero_fill; every other call, and the
 * parts o2n_zero_fill must write, go to the original memset at its second
 * instruction. Runs on game threads.
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t body;    /* 0x00 the original memset's second instruction (0: no hook) */
    uint32_t on;      /* 0x08 set once lazy memory passed its self-test */
    uint32_t pad;
    uint64_t skipped; /* 0x10 chunks left unmapped */
} O2nZeroFill;

static_assert(offsetof(O2nZeroFill, body) == 0x00, "hook_asm.s");
static_assert(offsetof(O2nZeroFill, on) == 0x08, "hook_asm.s");

extern O2nZeroFill g_o2n_zero_fill;

/* hook_asm.s: cmp x2, #0x20, lsl #12 */
#define O2N_ZERO_FILL_MIN 0x20000u

/* True for `cbz x2, <anywhere>`, the first instruction the hook replaces. */
static inline bool o2n_zero_fill_entry_ok(uint32_t insn)
{
    return (insn & 0xFF00001Fu) == 0xB4000002u;
}

void o2n_memset_entry(void);
/* The original memset (needs body). */
void *o2n_memset_orig(void *dst, int c, size_t n);
/* A zero fill of n bytes at dst (from o2n_memset_entry). */
void *o2n_zero_fill(void *dst, int c, size_t n);
