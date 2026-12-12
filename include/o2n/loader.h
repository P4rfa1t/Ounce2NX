#pragma once

/*
 * Loading game code into the launcher's own process (process model A).
 *
 * The image is built in heap memory, then aliased into the code region with
 * svcMapProcessCodeMemory and given per-segment permissions with
 * svcSetProcessMemoryPermission, the same primitive nx-hbloader uses for
 * NROs. Both SVCs need a real handle to our own process (the pseudo-handle
 * is rejected), which is obtained by sending CUR_PROCESS_HANDLE to ourselves
 * as a copied handle over a private session.
 *
 * Heap layout while a game is loaded (one contiguous heap):
 *
 *   [launcher heap, O2N_LAUNCHER_HEAP][arena source][game stack source]
 *   [pad to 2 MiB][game heap, created by the game's SetHeapSize]
 *
 * The heap can only grow and shrink at its end, so the arena source stays
 * where it is for as long as the game runs.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/nso.h"

/* The runtime's newlib heap. It also holds the GPU driver's transfer
   memory (O2N_NV_TRANSFERMEM, src/runtime/gfx_service.c). */
#define O2N_LAUNCHER_HEAP (48ULL << 20)
#define O2N_HEAP_ALIGN 0x200000ULL

/* Real handle to our own process; cached after the first call. */
uint32_t o2n_loader_self(uint32_t *out_rc);
/* Connects to sm: again after it was released; retries while the session
   slot is still being freed. Returns the last result. */
uint32_t o2n_sm_reopen(void);

/* Resizes the heap to O2N_LAUNCHER_HEAP + extra (extra 2 MiB aligned) and
 * returns the address right after the launcher heap. */
uint32_t o2n_heap_set_extra(uint64_t extra, uint64_t *extra_base);
uint64_t o2n_heap_base(void);

/* Our own NSO's mapped range (text through BSS). */
void o2n_loader_launcher_image(uint64_t *start, uint64_t *end);

/* Applies text RX, rodata R, data+BSS RW to one module mapped at base. */
uint32_t o2n_loader_protect_module(uint64_t base, const O2nNsoHeader *h, uint64_t size);

/* Unmaps one module (per segment, as nx-hbloader does). */
uint32_t o2n_loader_unmap_module(uint64_t dst, uint64_t src, const O2nNsoHeader *h,
                                 uint64_t size);
