#pragma once

/*
 * What the CPU's address translation costs (diagnostics at boot).
 *
 * A Cortex-A57 keeps 48 translations for code and 32 for data in its first
 * TLBs, each of up to 1 MiB, and 1024 for both in its second, each of up to a
 * page (4 KiB, 64 KiB or 2 MiB as the kernel mapped it). A read elsewhere
 * waits for a walk of the page tables first.
 */

#include <stdint.h>

/* Reads words of [addr, addr + size), one in each step of it and that lines
   times over in other cache lines, in an order no prefetcher follows and each
   read waiting for the one before: tenths of ns a read, the best of three
   rounds after a first one. step: a power of two from 4 KiB to 64 KiB. Up to
   256 KiB of lines stay in the L2 cache, so what is left is the translation;
   more also come from memory. The range must be readable. */
uint32_t o2n_page_walk_ns10(uint64_t addr, uint64_t size, uint32_t step, uint32_t lines);
