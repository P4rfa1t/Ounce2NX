/* What address translation costs, see o2n/pagewalk.h. */

#include "o2n/pagewalk.h"

#include <switch.h>

#define PLACES_MAX 4096u
#define LINES_MAX 64u

uint32_t o2n_page_walk_ns10(uint64_t addr, uint64_t size, uint32_t step, uint32_t lines)
{
    uint32_t places = 1, sh = 0;
    while (places < PLACES_MAX && places * 2ull * step <= size) {
        places *= 2;
        sh++;
    }
    uint32_t n = places;
    while (n < places * (uint64_t)LINES_MAX && n < places * (uint64_t)lines) {
        n *= 2;
    }
    /* The L2 cache's set comes from address bits 6 to 16: in 4 KiB steps the
       place gives the upper ones and its rest the lower, in larger steps the
       line inside the step gives most of them. */
    const uint32_t down = step <= 0x1000u ? 5 : 0;
    uint64_t best = UINT64_MAX;
    for (uint32_t pass = 0; pass < 4; pass++) {
        const uint64_t t0 = armGetSystemTick();
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t place = k & (places - 1), line = k >> sh;
            const uint32_t in = ((place >> down) + line * 17u) * 64u & (step - 1);
            const uint64_t at = addr + (uint64_t)place * step + in;
            const uint32_t v = *(const volatile uint32_t *)(uintptr_t)at;
            /* The next address waits for this read (the two exclusive-ors
               cancel out); the step is odd, so every k comes once. */
            __asm__ volatile("eor %w0, %w0, %w1\n\teor %w0, %w0, %w1" : "+r"(k) : "r"(v));
            k = (k + 0x9E55u) & (n - 1);
        }
        const uint64_t t = armGetSystemTick() - t0;
        best = pass && t < best ? t : best;
    }
    return (uint32_t)(armTicksToNs(best) * 10u / n);
}
