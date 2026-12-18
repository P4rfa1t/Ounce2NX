#include "shader_memory.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

int main(void)
{
    assert(o2n_shader_block_size(true, 0, 4u << 20) == 512u << 10);
    assert(o2n_shader_block_size(true, 1, 4u << 20) == 4u << 20);
    assert(o2n_shader_block_size(false, 0, 4u << 20) == 4u << 20);
    void *state = malloc(LZ4_sizeofState());
    assert(state);
    uint32_t seed = 42;
    for (unsigned pass = 0; pass < 2; pass++) {
        for (uint32_t size = 128; size <= (4u << 20); size *= 2) {
            uint8_t *data = malloc(size), *raw = malloc(size);
            assert(data && raw);
            for (unsigned i = 0; i < size; i++) {
                seed = seed * 1664525u + 1013904223u;
                data[i] = pass ? seed >> 24 : i % 8;
            }
            memcpy(raw, data, size);
            uint32_t n = size;
            assert(o2n_shader_pack_ram(NULL, raw, &n) == raw && n == size);
            uint8_t *buf = o2n_shader_pack_ram(state, raw, &n);
            if (pass || size < 256) {
                assert(n == size);
            } else {
                assert(n <= size * 3 / 4);
            }
            buf = o2n_shader_unpack_ram(buf, n, size);
            assert(buf && !memcmp(data, buf, size));
            free(buf);
            free(data);
        }
    }
    assert(!o2n_shader_unpack_ram(calloc(1, 4), 4, 4096));
    free(state);
    puts("shader RAM tests passed");
}
