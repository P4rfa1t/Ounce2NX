/* o2n_dksh_branch_returns (o2n/dksh_edit.h): an early return from main, as
   uam builds it (PRET at the start naming the epilogue, RET where the shader
   returns), becomes a branch to the epilogue.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_dksh_branch_returns.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

#define CTRL 0x001f8000fc0007ffull
#define NOP 0x50b0000000070f00ull
#define MOV 0x5c98078000270003ull
#define EXIT 0xe30000000007000full
#define RET_P0 0xe32000000000000full  /* @P0 RET */
#define RET_NP1 0xe32000000009000full /* @!P1 RET */
#define CAL 0xe260000000000040ull

static uint8_t ctl[0x100];
static uint8_t code[0x200];

static uint64_t pret_to(uint32_t at, uint32_t target)
{
    return 0xe270000000000000ull | (uint64_t)((target - (at + 8)) & 0xffffff) << 20;
}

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

/* A module of one program: type, entrypoint, constbuf1 offset and size. */
static void module(uint32_t type, uint32_t entry, uint32_t cb1_off, uint32_t cb1_size)
{
    memset(ctl, 0, sizeof(ctl));
    memset(code, 0, sizeof(code));
    O2nDkshHeader h = {O2N_DKSH_MAGIC, 0x18, sizeof(ctl), sizeof(code), 0x18, 1};
    memcpy(ctl, &h, sizeof(h));
    uint32_t ph[6] = {type, entry, 8, cb1_off, cb1_size, 0};
    memcpy(ctl + 0x18, ph, sizeof(ph));
}

/* The program uam builds for a pixel shader with two early returns, its
   code from 0x80 (entrypoint 0x30, then the 0x50-byte header). */
static void early_returns(uint32_t start)
{
    put(start + 0x00, CTRL);
    put(start + 0x08, pret_to(start + 0x08, start + 0x48));
    put(start + 0x10, NOP);
    put(start + 0x18, RET_P0);
    put(start + 0x20, CTRL);
    put(start + 0x28, MOV);
    put(start + 0x30, RET_NP1);
    put(start + 0x38, NOP);
    put(start + 0x40, RET_P0); /* a control word that reads as a RET: not an instruction */
    put(start + 0x48, EXIT);
    put(start + 0x50, 0xe2400fffff07000full); /* BRA to the EXIT */
    put(start + 0x58, NOP);
}

int main(void)
{
    /* Pixel shader: the PRET becomes a NOP, each RET a BRA to the PRET's
       target with the RET's predicate and condition. */
    module(1, 0x30, 0, 0);
    early_returns(0x80);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 3);
    assert(get(0x88) == NOP);
    assert(get(0x98) == 0xe24000000280000full); /* @P0 BRA +0x28 (to 0xc8) */
    assert(get(0xb0) == 0xe24000000109000full); /* @!P1 BRA +0x10 (to 0xc8) */
    assert(get(0xc0) == RET_P0);                /* control word left alone */
    assert(get(0xc8) == EXIT);

    /* Done once: a second pass finds nothing. */
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);

    /* Compute shader: its code starts at the entrypoint. */
    module(5, 0, 0, 0);
    early_returns(0);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 3);
    assert(get(0x08) == NOP);
    assert(get(0x18) == 0xe24000000280000full);

    /* A target at the start of 32 bytes names their first instruction (the
       GPU and Eden's decoder step over the control word): kept as it is. */
    module(1, 0x30, 0, 0);
    early_returns(0x80);
    put(0x88, pret_to(0x88, 0xc0));
    put(0xc0, CTRL);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 3);
    assert(get(0x98) == 0xe24000000200000full); /* @P0 BRA +0x20 (to 0xc0) */
    assert(get(0xc0) == CTRL);

    /* A PRET with no RET only goes. */
    module(1, 0x30, 0, 0);
    put(0x80, CTRL);
    put(0x88, pret_to(0x88, 0xa8));
    put(0x90, MOV);
    put(0x98, NOP);
    put(0xa0, CTRL);
    put(0xa8, EXIT);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 1);
    assert(get(0x88) == NOP);

    /* Left as they are: a subroutine call, two PRETs, a target outside the
       program, a RET without a PRET. */
    uint8_t before[sizeof(code)];
    module(1, 0x30, 0, 0);
    early_returns(0x80);
    put(0x90, CAL);
    memcpy(before, code, sizeof(code));
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    assert(!memcmp(before, code, sizeof(code)));

    module(1, 0x30, 0, 0);
    early_returns(0x80);
    put(0x90, pret_to(0x90, 0xc8));
    memcpy(before, code, sizeof(code));
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    assert(!memcmp(before, code, sizeof(code)));

    module(1, 0x30, 0, 0);
    early_returns(0x80);
    put(0x88, pret_to(0x88, 0x400));
    memcpy(before, code, sizeof(code));
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    assert(!memcmp(before, code, sizeof(code)));

    module(1, 0x30, 0, 0);
    early_returns(0x80);
    put(0x88, NOP);
    memcpy(before, code, sizeof(code));
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    assert(!memcmp(before, code, sizeof(code)));

    /* Constants after the program (constbuf1) are not code. */
    module(1, 0x30, 0x100, 0x40);
    early_returns(0x80);
    put(0x108, pret_to(0x108, 0x110));
    put(0x110, RET_P0);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 3);
    assert(get(0x108) == pret_to(0x108, 0x110));
    assert(get(0x110) == RET_P0);

    /* Not a module: nothing. */
    module(1, 0x30, 0, 0);
    early_returns(0x80);
    ctl[0] = 0;
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, sizeof(code)) == 0);
    module(1, 0x30, 0, 0);
    early_returns(0x80);
    assert(o2n_dksh_branch_returns(ctl, 0x20, code, sizeof(code)) == 0);
    assert(o2n_dksh_branch_returns(ctl, sizeof(ctl), code, 0x40) == 0);
    return 0;
}
