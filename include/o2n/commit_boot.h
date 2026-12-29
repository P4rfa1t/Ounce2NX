#pragma once

/* Lazy memory on the launcher thread (src/runtime/commit_boot.c). See
   o2n/commit.h. */

#include <stdbool.h>
#include <stdint.h>

/* Places a heap_size heap's memory at the top of the alias region and, with
   aliased, the game's heap in the code region as code-memory aliases of it
   (o2n/heapalias.h); runs the self-tests (map, a resumed fault with every
   register checked, the cost of a fault, mapping ahead of an SVC), reserves
   the ranges from libnx and switches the gate to it. If the aliases cannot
   be set up or fail the self-test, the heap is the alias region range
   itself, as without aliased. chunk_shift: log2 of the chunk size.
   diagnostics: also tests atomics on misaligned addresses. Returns
   false, with the reason logged, if lazy memory cannot be used; the game
   then gets the real heap. */
bool o2n_commit_start(uint64_t heap_size, uint32_t chunk_shift, bool aliased, bool diagnostics);

/* Boot only, after failed lending with an empty heap. */
void o2n_commit_direct(void);

/* Exercise the wait trampoline before enabling it on game threads. */
bool o2n_commit_wait_boot(uint32_t seconds);

/* Private tail of the hidden zram range, allocated on demand. */
uint64_t o2n_reclaim_reserve_target(void);
void o2n_reclaim_reserve_setup(uint64_t base);

/* Turns the maps of whole 2 MiB on (o2n/commit.h, Blocks). free_mib:
   lazy_block_free_mib (o2n/config.h). At the end of the boot, after the
   self-tests, which look at single chunks. */
void o2n_commit_large_pages(uint32_t free_mib);

/* One status line (and, if final, the faulting pcs). Nothing if lazy memory
   is off. */
void o2n_commit_log_status(bool final);

/* True once the self-test saw o2n_safe_all_zero fail softly on an unmapped
   page: diagnostics may then read game memory with it. */
bool o2n_commit_safe_reads(void);

/* The GPU partition at the start of the side range (o2n/gate.h lazy_side). */
#define O2N_SIDE_SIZE (256ULL << 20)

/* svcMapPhysicalMemory / svcUnmapPhysicalMemory (commit_asm.s). */
uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t size);
uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t size);
