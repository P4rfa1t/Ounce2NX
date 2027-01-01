#include "o2n/shader_warm.h"
#include "o2n/linering.h"

#include <assert.h>
#include <stdio.h>

static void check_priority(void)
{
    O2nShaderWarm warm = {0};
    for (unsigned i = 1; i <= 5; i++) {
        assert(o2n_shader_warm_add(&warm, i));
    }
    assert(!o2n_shader_warm_add(&warm, 4));
    assert(!o2n_shader_warm_add(&warm, 3));
    for (unsigned i = 0; i < 300; i++) {
        o2n_shader_warm_hit(&warm, warm.slots[o2n_shader_warm_slot(&warm, 5)]);
    }
    assert(warm.count == 5 && warm.hits[4] == UINT8_MAX);
    const uint64_t expected[] = {1, 5, 2, 3, 4};
    for (unsigned i = 0; i < warm.count; i++) {
        assert(o2n_shader_warm_pick(&warm, i % 2) == expected[i]);
        assert(o2n_shader_warm_pick(&warm, false) == expected[i]);
        warm.next++;
    }
    assert(!o2n_shader_warm_pick(&warm, true));
    assert(!o2n_shader_warm_add(&warm, 5));
}

static void check_batch(void)
{
    assert(!o2n_shader_list_due(0, 4096, 0, false, true));
    assert(!o2n_shader_list_due(17, 4096, O2N_SHADER_LIST_NS - 1, false, false));
    assert(o2n_shader_list_due(17, 4096, O2N_SHADER_LIST_NS, false, false));
    assert(!o2n_shader_list_due(17, 4096, O2N_SHADER_LIST_NS, true, false));
    assert(o2n_shader_list_due(17, 4096, 0, true, true));
    assert(o2n_shader_list_due(1024, 4096, 0, false, false));
    assert(!o2n_shader_list_due(1024, 4096, 0, true, false));
    assert(o2n_shader_list_due(2048, 4096, 0, true, false));
}

static void check_spare(void)
{
    unsigned bs = 4u << 20;
    for (unsigned i = 0; i <= 4; i++) {
        assert(bs == ((4u << 20) >> i));
        assert(o2n_shader_spare_fits(bs, bs));
        assert(!o2n_shader_spare_fits(bs, bs + 1));
        assert(!o2n_shader_spare_fits(bs - 1, 1));
        bs = o2n_codeblk_smaller(bs, O2N_CODE_SMALL_MIN);
    }
    assert(bs == 0 && !o2n_shader_spare_fits(bs, 1));
    assert(!o2n_shader_spare_fits(O2N_CODE_SMALL_MIN, 0));
}

int main(void)
{
    check_priority();
    check_batch();
    check_spare();
    O2nShaderWarm warm = {0};
    static char bytes[O2N_WARM_RING_BYTES];
    O2nLineRing ring = {.buf = bytes, .size = sizeof(bytes)};
    assert(!o2n_shader_warm_add(&warm, 0));
    assert(!o2n_shader_warm_key("-000000000000001\n"));
    assert(!o2n_shader_warm_key("00000000000000f"));
    assert(!o2n_shader_warm_key("00000000000000ffextra\n"));
    assert(!o2n_shader_warm_key("00000000000000ff"));
    assert(o2n_shader_warm_key("00000000000000Ff\r\n") == 255);
    assert(o2n_shader_warm_key("ffffffffffffffff\n") == UINT64_MAX);
    for (unsigned n = 0; n < O2N_WARM_MAX; n++) {
        char line[32];
        unsigned key = 1 + n * 4096; /* all collide */
        assert(snprintf(line, sizeof(line), "%016x\n", key) == 17);
        assert(o2n_shader_warm_add(&warm, o2n_shader_warm_key(line)));
        assert(!o2n_shader_warm_add(&warm, key));
        assert(warm.keys[n] == key);
        assert(o2n_linering_put(&ring, line, 17));
    }
    assert(warm.count == O2N_WARM_MAX && !o2n_shader_warm_add(&warm, 2));
    const char *a, *b;
    uint32_t an, bn;
    assert(o2n_linering_peek(&ring, &a, &an, &b, &bn) == 17 * O2N_WARM_MAX);
    assert(!bn && !ring.dropped);
    o2n_linering_take(&ring, an);
    assert(!o2n_linering_peek(&ring, &a, &an, &b, &bn));
    uint64_t heap = 48u << 20;
    uint64_t used = heap - O2N_WARM_SPARE - O2N_WARM_BYTES;
    assert(o2n_shader_warm_room(heap, used, O2N_WARM_BYTES));
    assert(!o2n_shader_warm_room(heap, used + 1, O2N_WARM_BYTES));
    assert(!o2n_shader_warm_room(heap, 0, O2N_WARM_BYTES + 1));
    assert(!o2n_shader_warm_room(heap, UINT64_MAX, 1));
    assert(!o2n_shader_warm_room(heap, 0, 0));
}
