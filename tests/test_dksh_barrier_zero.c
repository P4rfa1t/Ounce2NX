/* o2n_dksh_barrier_zero (o2n/dksh_edit.h): a barrier whose ID or thread
   count is the zero register (uam: BAR.SYNC RZ, RZ) gets the same 0 as an
   immediate, the form emulators' recompilers take.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_dksh_barrier_zero.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

#define CTRL 0x001f8000fc0007ffull
#define EXIT 0xe30000000007000full
#define BAR_RZ_RZ 0xf0a803800ff7ff00ull  /* BAR.SYNC RZ, RZ (as uam emits it) */
#define BAR_0_0 0xf0a81b8000070000ull    /* BAR.SYNC 0, 0 */
#define BAR_R2_RZ 0xf0a803800ff70200ull  /* BAR.SYNC R2, RZ */
#define BAR_RZ_R3 0xf0a803800037ff00ull  /* BAR.SYNC RZ, R3 */

static uint8_t ctl[0x100];
static uint8_t code[0x200];

static void put(uint32_t at, uint64_t w)
{
    memcpy(code + at, &w, 8);
}

static uint64_t get(uint32_t at)
{
    uint64_t w;
    memcpy(&w, code + at, 8);
    return w;
}

static void module(uint32_t type, uint32_t entry)
{
    memset(ctl, 0, sizeof(ctl));
    memset(code, 0, sizeof(code));
    O2nDkshHeader h = {O2N_DKSH_MAGIC, 0x18, sizeof(ctl), sizeof(code), 0x18, 1};
    memcpy(ctl, &h, sizeof(h));
    uint32_t ph[6] = {type, entry, 8, 0, 0, 0};
    memcpy(ctl + 0x18, ph, sizeof(ph));
}

int main(void)
{
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, BAR_RZ_RZ);
    put(0x10, BAR_R2_RZ);
    put(0x18, BAR_0_0);
    put(0x20, BAR_RZ_RZ); /* a control word */
    put(0x28, BAR_RZ_R3);
    put(0x30, EXIT);
    assert(o2n_dksh_barrier_zero(ctl, sizeof(ctl), code, sizeof(code)) == 3);
    /* Both zero registers: both immediates, the rest of the word kept. */
    assert(get(0x08) == BAR_0_0);
    /* A real register stays; its zero-register count becomes 0. */
    assert(get(0x10) == 0xf0a8138000070200ull);
    assert(get(0x18) == BAR_0_0);
    assert(get(0x20) == BAR_RZ_RZ);
    /* RZ as the ID with a real thread count register. */
    assert(get(0x28) == 0xf0a80b8000370000ull);
    assert(get(0x30) == EXIT);
    assert(o2n_dksh_barrier_zero(ctl, sizeof(ctl), code, sizeof(code)) == 0);

    /* Not a module: nothing changes. */
    module(5, 0);
    put(0x08, BAR_RZ_RZ);
    ctl[0] ^= 1;
    assert(o2n_dksh_barrier_zero(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    assert(get(0x08) == BAR_RZ_RZ);
    return 0;
}
