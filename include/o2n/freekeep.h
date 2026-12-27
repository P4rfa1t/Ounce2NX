#pragma once

/*
 * Pool memory the large-free drop keeps (o2n/freedrop.h). A game may make a
 * pool's storage, initialize the pool, finalize it and free the storage
 * again for every frame: SDL's NVN backend does it for each command buffer
 * (its command memory and two buffers, 12 MiB). Giving those blocks back at
 * each free makes the next frame's pools map new memory, and when memory
 * runs short the new pool waits for it or goes without.
 *
 * nvnMemoryPoolFinalize notes the pool's storage (address and size); the
 * free of a block that holds a storage finalized just before keeps its
 * memory when that address and size were finalized before too, and the
 * block is not larger than O2N_FREE_KEEP_MAX. The storage may start a little
 * into the block (O2N_FREE_KEEP_LEAD): an aligned allocation (SDL's) asks
 * for more, hands out the first aligned address past a word of its own and
 * frees the block it got. Game threads; lock-free. A torn entry only changes
 * one free's choice, and keeping or giving back are both safe.
 */

#include <stdbool.h>
#include <stdint.h>

#define O2N_FREE_KEEP_SEEN 32   /* pool storages remembered */
#define O2N_FREE_KEEP_RECENT 8  /* finalized storages a free may follow */
#define O2N_FREE_KEEP_MAX (32ull << 20)
#define O2N_FREE_KEEP_LEAD 0x10000u /* storage at most this far into the block */

typedef struct {
    uint64_t seen_addr[O2N_FREE_KEEP_SEEN];
    uint64_t seen_size[O2N_FREE_KEEP_SEEN];
    uint32_t seen_count[O2N_FREE_KEEP_SEEN];
    uint32_t seen_next;
    uint32_t recent_next;
    uint64_t recent[O2N_FREE_KEEP_RECENT]; /* addresses; 0: none */
    uint64_t kept, kept_bytes;            /* frees that kept their memory */
} O2nFreeKeep;

extern O2nFreeKeep g_o2n_free_keep;

/* A pool's storage [addr, addr + size) was finalized. */
void o2n_free_keep_note(O2nFreeKeep *k, uint64_t addr, uint64_t size);
/* Whether the free of the block at addr (size bytes) keeps its memory. */
bool o2n_free_keep_take(O2nFreeKeep *k, uint64_t addr, uint64_t size);
