/* Host test of o2n/slotmap.h against the search it replaces. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/slotmap.h"

#define N 4096u

int main(void)
{
    static uint64_t m[N / 64];
    static uint8_t used[N];
    srand(176);
    for (uint32_t step = 0; step < 400000; step++) {
        uint32_t want = 0;
        while (want < N && used[want]) {
            want++;
        }
        uint32_t got = o2n_slotmap_first(m, N);
        if (got != want) {
            printf("step %u: slot %u, not %u\n", step, got, want);
            return 1;
        }
        /* Fills up, stays full for a while, empties again. */
        uint32_t take = (step / 20000) % 2 ? 30 : 70;
        if ((uint32_t)rand() % 100 < take) {
            if (got < N) {
                used[got] = 1;
                o2n_slotmap_take(m, got);
            }
        } else {
            uint32_t i = (uint32_t)rand() % N;
            used[i] = 0;
            o2n_slotmap_free(m, i);
        }
    }
    memset(m, 0xFF, sizeof(m));
    if (o2n_slotmap_first(m, N) != N) {
        return 1;
    }
    puts("slot map passed");
    return 0;
}
