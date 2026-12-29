#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/nso.h"
#include "o2n/util.h"

typedef struct {
    const uint8_t *data;
    size_t size, limit;
} Input;

static bool read_at(void *ctx, uint64_t offset, void *dst, size_t size)
{
    const Input *in = ctx;
    if (offset > in->size || size > in->size - offset || size > in->limit) {
        return false;
    }
    memcpy(dst, in->data + offset, size);
    return true;
}

static void test_lz4(void)
{
    enum { LIT = 65278, DIST = 65278, MATCH = 66000, TAIL = 5 };
    uint8_t *compressed = malloc(2 * O2N_NSO_INPUT_SIZE);
    uint8_t *output = malloc(LIT + MATCH + TAIL);
    uint8_t *scratch = malloc(O2N_NSO_INPUT_SIZE);
    assert(compressed && output && scratch);
    size_t n = 0;
    compressed[n++] = 0xff;
    size_t ext = LIT - 15;
    while (ext >= 255) {
        compressed[n++] = 255;
        ext -= 255;
    }
    compressed[n++] = (uint8_t)ext;
    for (size_t i = 0; i < LIT; i++) {
        compressed[n++] = (uint8_t)(i % 251);
    }
    assert(n == O2N_NSO_INPUT_SIZE - 1);
    compressed[n++] = DIST & 255;
    compressed[n++] = DIST >> 8;
    ext = MATCH - 19;
    while (ext >= 255) {
        compressed[n++] = 255;
        ext -= 255;
    }
    compressed[n++] = (uint8_t)ext;
    compressed[n++] = TAIL << 4;
    memset(compressed + n, 0xa5, TAIL);
    n += TAIL;
    Input input = {compressed, n, O2N_NSO_INPUT_SIZE};
    const size_t cap = LIT + MATCH + TAIL;
    assert(o2n_lz4_stream(read_at, &input, 0, n, scratch, O2N_NSO_INPUT_SIZE, output, cap) ==
           (long)cap);
    for (size_t i = 0; i < LIT + MATCH; i++) {
        assert(output[i] == (uint8_t)((i % LIT) % 251));
    }
    for (size_t i = LIT + MATCH; i < cap; i++) {
        assert(output[i] == 0xa5);
    }
    assert(o2n_lz4_stream(read_at, &input, 0, n - 1, scratch, O2N_NSO_INPUT_SIZE, output, cap) ==
           -1);
    assert(o2n_lz4_stream(read_at, &input, 0, n, scratch, O2N_NSO_INPUT_SIZE, output, cap - 1) ==
           -1);
    input.size--;
    assert(o2n_lz4_stream(read_at, &input, 0, n, scratch, O2N_NSO_INPUT_SIZE, output, cap) ==
           -2);
    input.size++;
    compressed[O2N_NSO_INPUT_SIZE - 1] = 0;
    compressed[O2N_NSO_INPUT_SIZE] = 0;
    assert(o2n_lz4_stream(read_at, &input, 0, n, scratch, O2N_NSO_INPUT_SIZE, output, cap) ==
           -1);
    free(scratch);
    free(output);
    free(compressed);
}

static void test_nso(void)
{
    const uint8_t packed[] = {0x15, 'x', 1, 0, 0x50, 'a', 'b', 'c', 'd', 'e'};
    const char *expected[] = {"xxxxxxxxxxabcde", "rodata", "data"};
    size_t sizes[] = {15, 6, 4};
    size_t stored[] = {sizeof(packed), 6, 4};
    uint8_t file[O2N_NSO_HEADER_SIZE + sizeof(packed) + 10] = {0};
    memcpy(file, "NSO0", 4);
    o2n_wr32(file + 0x0c, 0x39);
    size_t at = O2N_NSO_HEADER_SIZE;
    for (unsigned i = 0; i < 3; i++) {
        o2n_wr32(file + 0x10 + 16 * i, (uint32_t)at);
        o2n_wr32(file + 0x14 + 16 * i, 0x1000u * i);
        o2n_wr32(file + 0x18 + 16 * i, (uint32_t)sizes[i]);
        o2n_wr32(file + 0x60 + 4 * i, (uint32_t)stored[i]);
        o2n_sha256(expected[i], sizes[i], file + 0xa0 + 32 * i);
        memcpy(file + at, i == 0 ? (const void *)packed : expected[i], stored[i]);
        at += stored[i];
    }
    O2nNsoHeader hdr;
    char err[128];
    assert(o2n_nso_parse(file, O2N_NSO_HEADER_SIZE, sizeof(file), &hdr, err, sizeof(err)) == 0);
    o2n_wr32(file + 0x0c, 0x7f);
    assert(!o2n_nso_parse(file, sizeof(file), sizeof(file), &hdr, err, sizeof(err)));
    for (unsigned i = 0; i < 3; i++) {
        assert(hdr.seg[i].compressed && hdr.seg[i].hashed);
    }
    o2n_wr32(file + 0x0c, 0xf9);
    assert(o2n_nso_parse(file, sizeof(file), sizeof(file), &hdr, err, sizeof(err)) == -1);
    o2n_wr32(file + 0x0c, 0x39 | O2N_NSO_EXECUTE_ONLY);
    assert(!o2n_nso_parse(file, sizeof(file), sizeof(file), &hdr, err, sizeof(err)));
    assert(hdr.flags == 0x79 && hdr.seg[0].compressed && !hdr.seg[1].compressed);
    uint8_t *dst = calloc(1, 0x3000);
    assert(dst);
    uint8_t scratch[3];
    Input input = {file, sizeof(file), sizeof(file)};
    assert(o2n_nso_load(&hdr, read_at, &input, sizeof(file), dst, 0x3000,
                        scratch, sizeof(scratch), err, sizeof(err)) == 0);
    for (unsigned i = 0; i < 3; i++) {
        assert(memcmp(dst + 0x1000 * i, expected[i], sizes[i]) == 0);
    }
    file[sizeof(file) - 1] ^= 1;
    assert(o2n_nso_load(&hdr, read_at, &input, sizeof(file), dst, 0x3000,
                        scratch, sizeof(scratch), err, sizeof(err)) == -1);
    assert(strstr(err, "SHA-256 mismatch"));
    input.size--;
    assert(o2n_nso_load(&hdr, read_at, &input, sizeof(file), dst, 0x3000,
                        scratch, sizeof(scratch), err, sizeof(err)) == -2);
    assert(o2n_nso_parse(file, O2N_NSO_HEADER_SIZE, sizeof(file) - 1, &hdr, err, sizeof(err)) ==
           -1);
    o2n_wr32(file + 0x24, 0);
    assert(o2n_nso_parse(file, O2N_NSO_HEADER_SIZE, sizeof(file), &hdr, err, sizeof(err)) == -1);
    assert(strstr(err, "overlaps"));
    free(dst);
}

int main(void)
{
    test_lz4();
    test_nso();
    return 0;
}
