/* o2n_dksh_ubo_loads (o2n/dksh_edit.h): a compute shader's 32-bit load at a
   fixed offset from a uniform buffer it reads through global memory (uam:
   LDC.64 of the buffer's storage descriptor in bank 0, then LDG.E from that
   address) becomes a read of the same word from a constant bank (MOV Rd,
   c[bank][offset]), so that an address the shader loads there is one a
   recompiler can trace to a constant bank.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_dksh_ubo_loads.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

/* Maxwell encodings, made up for the test: each word built from its fields
   (predicate PT unless changed). */
#define SLOT(stall, yield, wbar, rbar, wait, reuse) \
    ((uint64_t)(stall) | (uint64_t)(yield) << 4 | (uint64_t)(wbar) << 5 | \
     (uint64_t)(rbar) << 8 | (uint64_t)(wait) << 11 | (uint64_t)(reuse) << 17)
#define CTRL (SLOT(1, 1, 7, 7, 0, 0) | SLOT(2, 0, 0, 7, 0, 1) << 21 | SLOT(4, 1, 7, 7, 1, 0) << 42)
/* LDC.64 Rd, c[0x0][off] */
#define LDC64(rd, off) (0xef95000000000000ull | (uint64_t)(off) << 20 | 7ull << 16 | 0xffull << 8 | (rd))
/* LDG.E Rd, [Ra+off] */
#define LDG(rd, ra, off) (0xeed4200000000000ull | (uint64_t)(off) << 20 | 7ull << 16 | \
                          (uint64_t)(ra) << 8 | (rd))
/* LDG.E.CG Rd, [Ra] */
#define LDG_CG(rd, ra) (LDG(rd, ra, 0) | 1ull << 46)
/* SHL Rd, Ra, imm */
#define SHL(rd, ra, imm) (0x3848000000000000ull | (uint64_t)(imm) << 20 | 7ull << 16 | \
                          (uint64_t)(ra) << 8 | (rd))
/* IADD Rd, Ra, Rb */
#define IADD(rd, ra, rb) (0x5c10000000000000ull | (uint64_t)(rb) << 20 | 7ull << 16 | \
                          (uint64_t)(ra) << 8 | (rd))
/* TEXS Rd, Ra with a second destination Rd2 (bits 28-35) */
#define TEXS(rd, ra, rd2) (0xd822000000070000ull | (uint64_t)(rd2) << 28 | (uint64_t)(ra) << 8 | (rd))
#define EXIT 0xe30000000007000full

/* The address of the buffer at bank 0 + 0x140 in R2:R3, then words of it. */
#define LDC_R2 LDC64(2, 0x140)
#define LDG_R8_40 LDG(8, 2, 0x40)
#define LDG_R9_44 LDG(9, 2, 0x44)
#define LDG_R2_30 LDG(2, 2, 0x30)

#define BANK 3u
#define DESC 0x140u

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

/* MOV Rd, c[bank][off] with the load's predicate. */
static uint64_t mov(uint64_t ldg, uint32_t bank, uint32_t off)
{
    return 0x4c98000000000000ull | (ldg & 0xF00FFull) | (uint64_t)(off / 4) << 20 |
           (uint64_t)bank << 34 | 0xFull << 39;
}

/* Slot i's 21 bits of a control word. */
static uint32_t field(uint64_t ctrl, unsigned i)
{
    return (uint32_t)(ctrl >> (21 * i)) & 0x1FFFFFu;
}

/* The control of a load made a constant bank read: the most stall cycles,
   no barriers of its own, no register reuse; its waits and yield kept. */
static uint32_t fixed(uint32_t f)
{
    return (f & (0x3Fu << 11 | 1u << 4)) | 0xFu | 7u << 5 | 7u << 8;
}

int main(void)
{
    /* A uam-style sequence. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, LDG_R9_44);
    put(0x20, CTRL);
    put(0x28, SHL(10, 7, 2));
    put(0x30, LDG_R2_30);
    put(0x38, LDG_CG(10, 2)); /* R2 is the word just loaded, not the address */
    put(0x40, CTRL);
    put(0x48, EXIT);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 3);
    assert(get(0x08) == LDC_R2);
    assert(get(0x10) == mov(LDG_R8_40, BANK, 0x40));
    assert(get(0x10) == 0x4c98078c01070008ull);
    assert(get(0x18) == mov(LDG_R9_44, BANK, 0x44));
    assert(get(0x28) == SHL(10, 7, 2));
    assert(get(0x30) == mov(LDG_R2_30, BANK, 0x30));
    assert(get(0x38) == LDG_CG(10, 2));
    assert(get(0x48) == EXIT);
    /* The loads' control: slots 1 and 2 of the first bundle, slot 1 of the
       second; the rest as they were. */
    assert(field(get(0x00), 0) == field(CTRL, 0));
    assert(field(get(0x00), 1) == fixed(field(CTRL, 1)));
    assert(field(get(0x00), 2) == fixed(field(CTRL, 2)));
    assert(get(0x00) >> 63 == CTRL >> 63);
    assert(field(get(0x20), 0) == field(CTRL, 0));
    assert(field(get(0x20), 1) == fixed(field(CTRL, 1)));
    assert(field(get(0x20), 2) == field(CTRL, 2));
    /* Done: nothing more to change. */
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);

    /* Another storage descriptor's address: not this buffer. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), 0x150, BANK) == 0);
    assert(get(0x10) == LDG_R8_40);

    /* The address's high word written in between (IADD R3, R3, R4). */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, IADD(3, 3, 4));
    put(0x18, LDG_R8_40);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);
    assert(get(0x18) == LDG_R8_40);

    /* A texture instruction's second destination (TEXS R9, R8 and R2). */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, TEXS(9, 8, 2)); /* second destination R2, the address's low word */
    put(0x18, LDG_R8_40);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);
    assert(get(0x18) == LDG_R8_40);

    /* A branch lands between them: the address may come from elsewhere. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, 0xe24000000007000full | (uint64_t)(0x28 - 0x18) << 20); /* BRA to 0x28 */
    put(0x18, EXIT);
    put(0x20, CTRL);
    put(0x28, LDG_R8_40);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);
    assert(get(0x28) == LDG_R8_40);

    /* Loads that stay: 64-bit, not .E, negative, past 64 KiB, unaligned;
       a predicated one is made with its predicate (@!P1). */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, (LDG_R8_40 & ~(7ull << 48)) | 5ull << 48);
    put(0x18, LDG_R8_40 & ~(1ull << 45));
    put(0x20, CTRL);
    put(0x28, (LDG_R8_40 & ~(0xFFFFFFull << 20)) | 0xFFFFC0ull << 20);
    put(0x30, (LDG_R8_40 & ~(0xFFFFFFull << 20)) | 0x10000ull << 20);
    put(0x38, (LDG_R8_40 & ~(0xFFFFFFull << 20)) | 0x42ull << 20);
    put(0x40, CTRL);
    put(0x48, (LDG_R8_40 & ~(0xFull << 16)) | 0x9ull << 16);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 1);
    assert(get(0x10) == ((LDG_R8_40 & ~(7ull << 48)) | 5ull << 48));
    assert(get(0x18) == (LDG_R8_40 & ~(1ull << 45)));
    assert(get(0x48) == (0x4c98078c01090008ull));

    /* A predicated LDC may not have run: nothing. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, (LDC_R2 & ~(0xFull << 16)) | 0x1ull << 16);
    put(0x10, LDG_R8_40);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);

    /* An indirect jump (JMX) anywhere: the targets are not known. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    put(0x18, 0xe20000000007000full);
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);
    assert(get(0x10) == LDG_R8_40);

    /* Not a module: nothing changes. */
    module(5, 0);
    put(0x00, CTRL);
    put(0x08, LDC_R2);
    put(0x10, LDG_R8_40);
    ctl[0] ^= 1;
    assert(o2n_dksh_ubo_loads(ctl, sizeof(ctl), code, sizeof(code), DESC, BANK) == 0);
    assert(get(0x10) == LDG_R8_40);
    return 0;
}
