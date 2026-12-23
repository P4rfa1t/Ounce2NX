/* o2n_dksh_cache_hints (o2n/dksh_edit.h): surface loads and stores with a
   cache hint emulators do not take (SULD .CI/.CV, SUST .CS/.WT) get .CG,
   which caches them at L2 only, the level all SMs share.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_dksh_cache_hints.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

#define CTRL 0x001f8000fc0007ffull
#define NOP 0x50b0000000070f00ull
#define EXIT 0xe30000000007000full
/* SULD.D.32 / SUST.D.32 R0, [R2], bound slot 0, cache field at bits 24-25. */
#define SULD 0xeb10000000070200ull
#define SUST 0xeb30000000070200ull
#define CACHE(w, c) (((w) & ~(3ull << 24)) | (uint64_t)(c) << 24)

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

static void module(uint32_t type, uint32_t entry, uint32_t cb1_off, uint32_t cb1_size)
{
    memset(ctl, 0, sizeof(ctl));
    memset(code, 0, sizeof(code));
    O2nDkshHeader h = {O2N_DKSH_MAGIC, 0x18, sizeof(ctl), sizeof(code), 0x18, 1};
    memcpy(ctl, &h, sizeof(h));
    uint32_t ph[6] = {type, entry, 8, cb1_off, cb1_size, 0};
    memcpy(ctl + 0x18, ph, sizeof(ph));
}

/* A compute program from 0: every cache hint of both instructions. */
static void hints(void)
{
    put(0x00, CTRL);
    put(0x08, CACHE(SULD, 0)); /* .CA */
    put(0x10, CACHE(SULD, 1)); /* .CG */
    put(0x18, CACHE(SULD, 2)); /* .CI */
    put(0x20, CTRL);
    put(0x28, CACHE(SULD, 3)); /* .CV */
    put(0x30, CACHE(SUST, 0)); /* .WB */
    put(0x38, CACHE(SUST, 1)); /* .CG */
    put(0x40, CACHE(SUST, 3)); /* a control word that reads as SUST.WT */
    put(0x48, CACHE(SUST, 2)); /* .CS */
    put(0x50, CACHE(SUST, 3)); /* .WT */
    put(0x58, EXIT);
}

int main(void)
{
    /* The hints emulators refuse become .CG; the rest, and control words,
       stay as they are. */
    module(5, 0, 0, 0);
    hints();
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, sizeof(code)) == 4);
    assert(get(0x08) == CACHE(SULD, 0));
    assert(get(0x10) == CACHE(SULD, 1));
    assert(get(0x18) == CACHE(SULD, 1));
    assert(get(0x28) == CACHE(SULD, 1));
    assert(get(0x30) == CACHE(SUST, 0));
    assert(get(0x38) == CACHE(SUST, 1));
    assert(get(0x40) == CACHE(SUST, 3));
    assert(get(0x48) == CACHE(SUST, 1));
    assert(get(0x50) == CACHE(SUST, 1));
    assert(get(0x58) == EXIT);
    /* A second pass has nothing left to change. */
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, sizeof(code)) == 0);

    /* A pixel shader: code from the entrypoint's 0x50-byte header on. */
    module(1, 0x30, 0, 0);
    put(0x80, CTRL);
    put(0x88, CACHE(SULD, 3));
    put(0x90, EXIT);
    put(0x98, NOP);
    put(0x10, CACHE(SULD, 3)); /* in the header, not code */
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, sizeof(code)) == 1);
    assert(get(0x88) == CACHE(SULD, 1));
    assert(get(0x10) == CACHE(SULD, 3));

    /* Constant buffer 1 after the code is data. */
    module(5, 0, 0x60, 0x20);
    hints();
    put(0x68, CACHE(SULD, 3));
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, sizeof(code)) == 4);
    assert(get(0x68) == CACHE(SULD, 3));

    /* Not a module: nothing changes. */
    module(5, 0, 0, 0);
    hints();
    ctl[0] ^= 1;
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    ctl[0] ^= 1;
    assert(o2n_dksh_cache_hints(ctl, 8, code, sizeof(code)) == 0);
    assert(o2n_dksh_cache_hints(ctl, sizeof(ctl), code, 0x40) == 0);
    assert(get(0x28) == CACHE(SULD, 3));
    return 0;
}
