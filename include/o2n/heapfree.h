#pragma once

/*
 * What the game's own heaps free.
 *
 * A game takes its memory once and hands it out itself. What it frees is not
 * given back to the system: it stays mapped, full of data nobody needs. The
 * runtime cannot tell such data from data in use, so RAM compression packs it
 * and unpacks it. One title frees a world's 2 GiB and loads the next world
 * somewhere else in the same heap: on a Switch 1 both do not fit.
 *
 * Nintendo's heap library has one function that puts a block on a heap's list
 * of free blocks. Every way to free goes through it: a single block, the end
 * of one that was made smaller, and a whole heap with all that is in it, when
 * the heap goes back to the one it was made in. At startup the runtime looks
 * for this function in the game's code (o2n_heap_free_find). A game without it
 * runs as ever. game.ini heap_free (o2n/config.h) turns that off for a game,
 * or names the function where the game has a build of it not known here.
 *
 * The runtime runs the game's function first (o2n/hook.h, a wrap hook), which
 * returns the free block the memory is part of now, joined with its free
 * neighbours. Then it gives back every chunk of lazy memory that the freed
 * block was in and that lies whole in that free block (o2n_commit_drop_range).
 * The game's function runs with the heap's lock held, so no other thread can
 * have taken any of it. The next use of such a chunk maps a fresh, zero one.
 *
 * A free block begins with a header; the library reads and writes nothing
 * else of it before it hands it out again. The header stays:
 *
 *   +0x00  links to the free blocks beside it
 *   +0x12  u16  bytes skipped after the header for alignment
 *   +0x18  u64  bytes after that
 *
 * Giving back a chunk and mapping it again costs a thread about 0.2 ms. For
 * memory freed and taken again all the time (a work buffer of every frame)
 * that would be paid every time, so a chunk freed again soon after it was
 * given back stays mapped (o2n_heap_free_due). Not when a block of at least
 * O2N_HEAP_FREE_ALL bytes goes: that is the end of a whole heap, and all of it
 * goes. Such blocks have a stamp of their own against one freed every frame.
 * The large blocks of the SDK's own allocator (o2n/freedrop.h) go by the same
 * rule (o2n_free_give).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/commit.h"

/* A block's header. */
typedef struct {
    uint64_t next, prev;
    uint16_t tag, skipped;
    uint32_t pad;
    uint64_t size;
} O2nHeapBlock;

_Static_assert(offsetof(O2nHeapBlock, skipped) == 0x12 && offsetof(O2nHeapBlock, size) == 0x18 &&
                   sizeof(O2nHeapBlock) == 0x20,
               "the heap library's block header");

#define O2N_HEAP_FREE_ALL (16ull << 20)
/* The unit of time of o2n_heap_free_due: system ticks >> 22, 0.22 s. */
#define O2N_HEAP_FREE_TIME 22u

/* Giving back what the game frees in one way: the heaps' frees or the
   allocator's. */
typedef struct {
    uint16_t last;   /* the stamp of the blocks of O2N_HEAP_FREE_ALL bytes or more */
    uint16_t *stamp; /* one per chunk: when it was given back last (the same for both) */
    O2nCommit *commit;
    O2nCommitMapFn unmap;
    /* Told of each free that gave back memory: the freed block's size in
       bytes, the chunks that went and the ticks it took. */
    void (*freed)(uint64_t size, uint64_t chunks, uint64_t ticks);
    bool (*may_svc)(void); /* whether the thread may call the kernel now */
    uint64_t (*ticks)(void);
    /* Counters for the status line. */
    uint64_t frees;   /* frees that gave back memory */
    uint64_t dropped; /* chunks given back */
    uint64_t kept;    /* chunks left mapped: freed again soon after they were given back */
    uint64_t refused; /* chunks the kernel did not let go */
    uint64_t spent, longest; /* ticks in all, and of the longest free */
} O2nFreeGive;

/* Gives back the chunks of lazy memory that lie whole in [lo, hi), part of a
   block of size bytes the game frees: all that may go now by their stamps.
   Nothing may use that memory meanwhile. Runs on game threads. */
void o2n_free_give(O2nFreeGive *g, uint64_t lo, uint64_t hi, uint64_t size);

typedef struct {
    uint64_t body; /* the game's function (0: not hooked) */
    uint32_t on;   /* set once lazy memory runs and give is set */
    O2nFreeGive give;
} O2nHeapFree;

extern O2nHeapFree g_o2n_heap_free;

/* The hook's function, in place of the game's: block joins heap's free list.
   Returns the free block that holds it then, as the game's does. Runs on game
   threads. */
uint64_t o2n_heap_free_entry(void *heap, uint64_t block);

/* Whether memory with this stamp may be given back at time now, and the new
   stamp if so. The first time always; after that not before a wait, which
   begins with one unit of time, is twice as long (up to 128 units, 28 s) each
   time the memory is freed again within another wait as long, and gets shorter
   again when it is not. 0: never given back. */
bool o2n_heap_free_due(uint16_t *stamp, uint32_t now);

/* A function the runtime finds by its code (heapfind.c). */
typedef struct {
    uint32_t first;     /* its first instruction */
    uint32_t words;     /* how many it has */
    uint8_t sha256[32]; /* of all of them */
} O2nKnownCode;

/* How many times the functions known[0..n) are in text (words instructions),
   whole and unchanged; *off gets the byte offset of the last one found. */
uint32_t o2n_known_code_find(const uint32_t *text, uint64_t words, const O2nKnownCode *known,
                             uint32_t n, uint64_t *off);
/* The same for the heap library's function, in a module's code before the
   rewrite. Used only if it is found once in all the modules together. */
uint32_t o2n_heap_free_find(const uint32_t *text, uint64_t words, uint64_t *off);
