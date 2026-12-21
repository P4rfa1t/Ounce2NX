#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/dksh_edit.h"
#include "o2n/nvn_pack.h"

enum { CONTROL = 256, CODE = 512, START = 0x80, CONSTANTS = 256 };

static void put_op(uint8_t *code, uint32_t offset, uint32_t op)
{
    memcpy(code + offset + 4, &op, sizeof(op));
}

static void test_layout(void)
{
    /* An unaligned pack entry with a graphics header and a constant bank. */
    uint8_t storage[1 + CONTROL + CODE] = {0};
    uint8_t *module = storage + 1, *code = module + CONTROL;
    O2nDkshHeader dh = {O2N_DKSH_MAGIC, sizeof(dh), CONTROL, CODE, sizeof(dh), 1};
    const uint32_t ph[] = {1, 0x30, 8, CONSTANTS, 32};
    memcpy(module, &dh, sizeof(dh));
    memcpy(module + dh.programs_offset, ph, sizeof(ph));
    put_op(code, 0x70, 0xeed80000); /* Hardware header. */
    put_op(code, START, 0xeed80000); /* Scheduling word. */
    put_op(code, CONSTANTS + 8, 0xeed80000);
    put_op(code, START + 8, 0xeed00000); /* LDG, e.g. a read-only SSBO. */
    put_op(code, START + 16, 0xeb100000); /* SULD, e.g. a read-only image. */
    put_op(code, START + 24, 0xef500000); /* Local scratch store. */
    put_op(code, START + 32 + 8, 0xe3000000); /* EXIT. */
    assert(!o2n_dksh_graphics_may_store(module, CONTROL + CODE));

    const uint32_t writes[] = {
        0xb1f00000, 0xeedd3fff, 0xed83ffff, 0xeef3ffff, 0xebf9ffff,
        0xeb38ffff, 0xeb58ffff, 0xea78ffff, 0xead8ffff,
        0xea38ffff, 0xeab8ffff,
    };
    /* Include late instructions in the last bundle before the constants. */
    for (size_t i = 0; i < sizeof(writes) / sizeof(writes[0]); i++) {
        for (uint32_t slot = 8; slot < 32; slot += 8) {
            uint32_t at = CONSTANTS - 32 + slot;
            put_op(code, at, writes[i]);
            assert(o2n_dksh_graphics_may_store(module, CONTROL + CODE));
            put_op(code, at, 0);
        }
    }
    assert(!o2n_dksh_graphics_may_store(module, CONTROL + CODE));
    assert(o2n_dksh_graphics_may_store(NULL, CONTROL + CODE));
    assert(o2n_dksh_graphics_may_store(module, 8));
    assert(o2n_dksh_graphics_may_store(module, CONTROL + CODE - 1));

    uint32_t invalid = UINT32_MAX;
    memcpy(module + dh.programs_offset + 12, &invalid, sizeof(invalid));
    assert(o2n_dksh_graphics_may_store(module, CONTROL + CODE));
    dh.programs_offset = UINT32_MAX;
    memcpy(module, &dh, sizeof(dh));
    assert(o2n_dksh_graphics_may_store(module, CONTROL + CODE));
}

int main(int argc, char **argv)
{
    test_layout();
    /* Optional pairs of expected classification (0 or 1) and local DKSH path. */
    assert(argc % 2 == 1);
    for (int i = 1; i < argc; i += 2) {
        FILE *f = fopen(argv[i + 1], "rb");
        assert(f && fseek(f, 0, SEEK_END) == 0);
        long size = ftell(f);
        assert(size > 0 && (unsigned long)size <= UINT32_MAX);
        rewind(f);
        uint8_t *module = malloc((size_t)size);
        assert(module && fread(module, 1, (size_t)size, f) == (size_t)size);
        assert(o2n_dksh_graphics_may_store(module, (uint32_t)size) == (argv[i][0] == '1'));
        free(module);
        assert(fclose(f) == 0);
    }
    puts("DKSH graphics writes: passed");
    return 0;
}
