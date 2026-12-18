#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../src/runtime/nvn_push_buffers.h"

typedef struct {
    uint64_t cpu, gpu, size;
    unsigned calls;
} TestPool;

static uint64_t resolve(void *ctx, uint64_t addr, uint64_t size)
{
    TestPool *p = ctx;
    p->calls++;
    if (addr >= p->gpu && addr - p->gpu < p->size && size <= p->size - (addr - p->gpu)) {
        return addr;
    }
    if (addr >= p->cpu && addr - p->cpu < p->size && size <= p->size - (addr - p->cpu)) {
        return p->gpu + (addr - p->cpu);
    }
    return 0;
}

static bool contains(void *ctx, uint64_t addr, uint64_t size)
{
    return resolve(ctx, addr, size) != 0;
}

static void packet_shapes(void)
{
    /* The replay includes six-, eight-, seven- and three-row compute
       packets, a six-row graphics packet, and scalar updates in block 0. */
    const struct {
        bool compute;
        uint8_t block, count;
        uint16_t cpu_rows;
    } cases[] = {
        {true, 1, 6, 0x3b}, {true, 1, 8, 0xa6}, {true, 1, 7, 0x12},
        {true, 1, 3, 0x03}, {true, 1, 3, 0x07}, {true, 1, 6, 0x11},
        {false, 2, 6, 0x22}, {true, 1, 3, 0x07},
        {false, 1, 2, 0x03}, {false, 5, 16, 0x8001},
    };
    TestPool pool = {0x6c26a00000, 0x6d7e00000, 0x400000, 0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t push[0x800 / sizeof(uint64_t)] = {0}, before[0x800 / sizeof(uint64_t)];
        uint32_t offset = cases[i].block * O2N_PUSH_BUFFER_BLOCK;
        uint32_t size = cases[i].count * O2N_PUSH_BUFFER_ROW;
        uint64_t *row = push + offset / sizeof(uint64_t);
        push[0] = UINT64_C(0x3e4ccccd3e4ccccd);
        for (unsigned j = 0; j < cases[i].count; j++) {
            uint64_t base = (cases[i].cpu_rows & (1u << j)) ? pool.cpu : pool.gpu;
            row[2 * j] = base + (j == 0 ? 0x3ffa00 : j * 0x1000u);
            row[2 * j + 1] = j == 0 ? 0x100 : 0x200;
        }
        memcpy(before, push, sizeof(push));
        uint8_t layout = o2n_push_buffer_layout(cases[i].compute, offset, size);
        assert(layout && o2n_push_buffer_start(layout) == offset);
        assert(o2n_push_buffer_length(layout) == size);
        assert(o2n_push_buffer_packet((const uint8_t *)row, size, contains, &pool));
        assert(o2n_push_buffers((uint8_t *)push, sizeof(push), layout, resolve, &pool));
        assert(memcmp(push, before, offset) == 0);
        assert(memcmp((uint8_t *)push + offset + size, (uint8_t *)before + offset + size,
                      sizeof(push) - offset - size) == 0);
        for (unsigned j = 0; j < cases[i].count; j++) {
            assert(row[2 * j] == pool.gpu + (j == 0 ? 0x3ffa00 : j * 0x1000u));
            assert(row[2 * j + 1] == (j == 0 ? 0x100 : 0x200));
        }
        row[1] = 0x1000; /* past the end of the same pool */
        assert(!o2n_push_buffer_packet((const uint8_t *)row, size, contains, &pool));
        row[0] = UINT64_MAX;
        assert(!o2n_push_buffer_packet((const uint8_t *)row, size, contains, &pool));
    }
    assert(!o2n_push_buffer_layout(true, 0, 4));
    assert(!o2n_push_buffer_layout(false, 0x18, 32));
    assert(!o2n_push_buffer_layout(true, 0x200, 96));
    assert(!o2n_push_buffer_layout(false, 0x600, 96));
}

int main(void)
{
    packet_shapes();
    TestPool pool = {0x1000000000, 0x500000000, 0x400000, 0};
    uint64_t input[0x800 / sizeof(uint64_t)] = {0};
    uint64_t push[sizeof(input) / sizeof(input[0])];
    const unsigned block = 0x100 / sizeof(uint64_t);
    input[0] = pool.cpu + 4;
    input[block] = pool.cpu + 0x3e2600;
    input[block + 1] = 0x10000;
    input[block + 2] = pool.gpu + 0x800;
    input[block + 3] = 0x20;
    input[block + 6] = pool.cpu + 0x900;
    memcpy(push, input, sizeof(input));

    assert(o2n_push_buffers((uint8_t *)push, sizeof(push), 0x13, resolve, &pool));
    assert(pool.calls == 2);
    assert(push[0] == input[0] && push[block] == pool.gpu + 0x3e2600);
    assert(push[block + 1] == input[block + 1]);
    assert(push[block + 2] == input[block + 2] && push[block + 3] == input[block + 3]);
    assert(push[block + 4] == 0 && push[block + 6] == input[block + 6]);
    assert(input[block] == pool.cpu + 0x3e2600);

    memcpy(push, input, sizeof(input));
    push[block + 1] = 0x30000;
    assert(!o2n_push_buffers((uint8_t *)push, sizeof(push), 0x13, resolve, &pool));
    push[block] = UINT64_MAX;
    assert(!o2n_push_buffers((uint8_t *)push, sizeof(push), 0x13, resolve, &pool));
    assert(!o2n_push_buffers((uint8_t *)push, sizeof(push), 0x81, resolve, &pool));
    assert(!o2n_push_buffers((uint8_t *)push, sizeof(push), 0x10, resolve, &pool));
    return 0;
}
