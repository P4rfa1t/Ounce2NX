#pragma once

/*
 * Large frees of lazy memory (o2n/commit.h). A game that frees a large block
 * leaves its pages mapped, full of data it no longer needs: the zero-page
 * reclaim cannot take them (they are not zero) and RAM compression would
 * store them. One title frees a buffer of several hundred MiB for each file
 * it unpacks while it loads.
 *
 * The SDK's nn::mem::StandardAllocator::Free is hooked (o2n/hook.h) when its
 * first instruction is a hint (pacibsp, or the nop the rewrite may leave),
 * which does nothing on the Switch 1. o2n_free_entry (hook_asm.s) sends a
 * free of a page-aligned block, while the drop is on, to o2n_free_drop; then
 * every call goes on at the original's second instruction. The allocator
 * hands out blocks of more than a few KiB as whole pages, page-aligned, so
 * the test skips nearly every small free without asking the allocator.
 *
 * o2n_free_drop asks the allocator for the block's size
 * (StandardAllocator::GetSizeOf) and, for a block of at least
 * O2N_FREE_DROP_MIN bytes in lazy memory, gives back every whole chunk
 * inside it past its first page: this happens before the free, while the
 * block still belongs to the caller, so no other thread can have it yet. The
 * allocator's own words in a free block sit at its start; a later touch maps
 * a fresh, zero chunk. A buffer the game takes and frees for every frame
 * would pay for that every time: the rule of the heaps' frees decides
 * (o2n_free_give, o2n/heapfree.h), so a chunk freed again soon stays mapped.
 * Runs on game threads. A pool's storage the game makes and frees again and
 * again (o2n/freekeep.h) keeps its memory.
 *
 * game.ini heap_free = off (o2n/config.h) leaves this hook out too.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/heapfree.h"

/* StandardAllocator::Free and ::GetSizeOf in the SDK's symbol table. */
#define O2N_SDK_HEAP_FREE "_ZN2nn3mem17StandardAllocator4FreeEPv"
#define O2N_SDK_HEAP_SIZE_OF "_ZNK2nn3mem17StandardAllocator9GetSizeOfEPKv"

typedef struct {
    uint64_t body;    /* 0x00 the original Free's second instruction (0: no hook) */
    uint32_t on;      /* 0x08 set once lazy memory runs and give is set */
    uint32_t pad;
    uint64_t size_of; /* StandardAllocator::GetSizeOf */
    O2nFreeGive give;
} O2nFreeDrop;

_Static_assert(offsetof(O2nFreeDrop, body) == 0x00, "hook_asm.s");
_Static_assert(offsetof(O2nFreeDrop, on) == 0x08, "hook_asm.s");

extern O2nFreeDrop g_o2n_free_drop;

/* Blocks smaller than this are freed as they are. */
#define O2N_FREE_DROP_MIN 0x40000u

/* True for a hint instruction (pacibsp, paciasp, bti, nop): the first
   instruction the hook replaces, which the entry may skip. */
static inline bool o2n_free_drop_entry_ok(uint32_t insn)
{
    return (insn & 0xFFFFF01Fu) == 0xD503201Fu;
}

void o2n_free_entry(void);
/* A free of the page-aligned block p of the allocator alloc (from
   o2n_free_entry, before the original Free). */
void o2n_free_drop(void *alloc, void *p);
