/* o2n_dksh_ubo_pointer_uses (o2n/dksh_edit.h): how many global memory
   accesses of a compute program take the high word of their address from a
   word it loads at a fixed offset from a uniform buffer it reads through
   global memory: the buffers whose reads are worth a constant bank.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_dksh_ubo_pointer_uses.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

/* Maxwell encodings, made up for the test: each word built from its fields
   (predicate PT). */
#define SLOT(stall, yield, wbar, rbar, wait, reuse) \
    ((uint64_t)(stall) | (uint64_t)(yield) << 4 | (uint64_t)(wbar) << 5 | \
     (uint64_t)(rbar) << 8 | (uint64_t)(wait) << 11 | (uint64_t)(reuse) << 17)
#define CTRL (SLOT(1, 1, 7, 7, 0, 0) | SLOT(2, 0, 0, 7, 0, 1) << 21 | SLOT(4, 1, 7, 7, 1, 0) << 42)
#define R(r, at) ((uint64_t)(r) << (at))
#define LDC64(rd, off) (0xef95000000000000ull | R(off, 20) | 7ull << 16 | 0xffull << 8 | (rd))
#define LDG(rd, ra, off) (0xeed4200000000000ull | R(off, 20) | 7ull << 16 | R(ra, 8) | (rd))
#define LDG_CG(rd, ra) (LDG(rd, ra, 0) | 1ull << 46)                      /* LDG.E.CG Rd, [Ra] */
#define STG(ra, rs) (0xeedc200000000000ull | 7ull << 16 | R(ra, 8) | (rs))  /* STG.E [Ra], Rs */
#define MOV(rd, rb) (0x5c98078000000000ull | R(rb, 20) | 7ull << 16 | (rd))
#define MOV32I(rd, imm) (0x0100000000000000ull | R(imm, 20) | 7ull << 16 | 0xfull << 12 | (rd))
#define IADD_CC(rd, ra, rb) (0x5c10800000000000ull | R(rb, 20) | 7ull << 16 | R(ra, 8) | (rd))
#define IADD_X(rd, ra, rb) (0x5c10080000000000ull | R(rb, 20) | 7ull << 16 | R(ra, 8) | (rd))
#define FADD(rd, ra, rb) (0x5c58000000000000ull | R(rb, 20) | 7ull << 16 | R(ra, 8) | (rd))
#define EXIT 0xe30000000007000full

/* The buffer at bank 0 + 0x140 in R2:R3; words of it in R8, R9, R10. */
#define LDC_R2 LDC64(2, 0x140)
#define LDG_R8_40 LDG(8, 2, 0x40)
#define LDG_R9_44 LDG(9, 2, 0x44)
#define LDG_R10_30 LDG(10, 2, 0x30)

static uint8_t ctl[0x100];
static uint8_t code[0x200];

static void put(uint32_t at, uint64_t w)
{
    memcpy(code + at, &w, 8);
}

static void module(uint32_t type)
{
    memset(ctl, 0, sizeof(ctl));
    memset(code, 0, sizeof(code));
    O2nDkshHeader h = {O2N_DKSH_MAGIC, 0x18, sizeof(ctl), sizeof(code), 0x18, 1};
    memcpy(ctl, &h, sizeof(h));
    uint32_t ph[6] = {type, 0, 8, 0, 0, 0};
    memcpy(ctl + 0x18, ph, sizeof(ph));
}

static uint32_t uses(uint32_t desc)
{
    return o2n_dksh_ubo_pointer_uses(ctl, sizeof(ctl), code, sizeof(code), desc);
}

int main(void)
{
    /* The address's high word straight from the buffer: one use. */
    module(5);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, LDG_R9_44);
    put(0x20, CTRL);
    put(0x28, LDG_CG(6, 8));
    put(0x30, EXIT);
    assert(uses(0x140) == 1);
    assert(uses(0x150) == 0);

    /* Through a move and an add with carry: one use. */
    module(5);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, LDG_R9_44);
    put(0x20, CTRL);
    put(0x28, LDG_R10_30);
    put(0x30, MOV(7, 9));
    put(0x38, IADD_CC(6, 8, 10));
    put(0x40, CTRL);
    put(0x48, IADD_X(7, 7, 0xff));
    put(0x50, LDG_CG(12, 6));
    put(0x58, EXIT);
    assert(uses(0x140) == 1);

    /* Words used as data only (summed and stored): none. */
    module(5);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, FADD(9, 8, 8));
    put(0x20, CTRL);
    put(0x28, STG(4, 9));
    put(0x30, EXIT);
    assert(uses(0x140) == 0);

    /* A loaded word overwritten before the access (MOV32I R9, 1): none. */
    module(5);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, LDG_R9_44);
    put(0x20, CTRL);
    put(0x28, MOV32I(9, 1));
    put(0x30, LDG_CG(6, 8));
    put(0x38, EXIT);
    assert(uses(0x140) == 0);

    /* Not a compute module: none. */
    module(1);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, LDG_R9_44);
    put(0x20, CTRL);
    put(0x28, LDG_CG(6, 8));
    assert(uses(0x140) == 0);
    return 0;
}
