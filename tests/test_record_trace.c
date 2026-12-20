/* Synthetic record tree, no game assets. Link the portable config and hook code. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "o2n/config.h"
#include "o2n/hook.h"
#include "o2n/util.h"

static O2nGameInfo gi;
static uint64_t stack[2] = {7, 0}, nodes[2] = {0x200000, 9}, header[2];
static bool readable = true;

static bool read_pair(uint64_t a, void *dst, uint32_t n)
{
    assert(n == 16);
    if (!readable) {
        return false;
    }
    if (a == 0x10010) {
        memcpy(dst, stack, n);
    } else if (a == 0x90050) {
        memcpy(dst, nodes, n);
    } else if (a == nodes[0] + 7 * 0x4010 + 0x4000) {
        memcpy(dst, header, n);
    } else {
        return false;
    }
    return true;
}

#define TRACE "record_trace = 00112233445566778899aabbccddeeff 4 0x2a1403e8 12 0x3940a308 " \
              "20 0x3940bb89 21 8 19 22 25 26 27 28 0x50 0x10 0x4000 0x40 262144"

static void parse(const char *text, unsigned bad)
{
    const char *path = "record-trace-test.ini";
    FILE *f = fopen(path, "wx");
    assert(f && fputs(text, f) >= 0 && fputs("title_id = 1\n", f) >= 0 && !fclose(f));
    assert(o2n_game_info_load(&gi, path) && !remove(path));
    assert(gi.record_trace_bad_line == bad);
}

int main(void)
{
    parse(TRACE " extra\n", 1);
    parse(TRACE "\n" TRACE "\n", 2);
    parse("record_trace = invalid\n", 1);
    parse(TRACE " hold\n", 0);
    assert(gi.record_trace.hold);
    parse(TRACE "\n", 0);
    assert(!gi.record_trace.hold);
    const O2nRecordTrace *t = &gi.record_trace;
    assert(t->object == 28 && t->stride == 64 && t->node_sp == 16 && t->index == 21);
    uint8_t image[32] = {0}, id[16];
    for (unsigned i = 0; i < 16; ++i) {
        id[i] = (uint8_t)(i * 17);
    }
    o2n_wr32(image + 4, t->put_word);
    o2n_wr32(image + 12, t->read_word);
    o2n_wr32(image + 20, t->fault_word);
    assert(o2n_record_matches(t, id, image, sizeof(image)));
    assert(!o2n_record_matches(t, id, image, 23));
    id[15] ^= 1;
    assert(!o2n_record_matches(t, id, image, sizeof(image)));
    id[15] ^= 1;
    for (unsigned i = 4; i <= 20; i += 8) {
        image[i] ^= 1;
        assert(!o2n_record_matches(t, id, image, sizeof(image)));
        image[i] ^= 1;
    }
    uint64_t r[32] = {0};
    r[31] = 0x10000;
    r[22] = 0x90000;
    r[25] = nodes[0] + 7 * 0x4010;
    r[27] = 99 * 64;
    header[1] = (256ull << 32) | 99;
    O2nRecordView v = o2n_record_view(t, r, read_pair);
    assert(v.valid && v.header && v.consistent && v.node == 7 && v.index == 0);
    assert(v.capacity == 256 && v.container == v.data && v.count == 99);
    r[26] = 98 * 64;
    r[25] = header[0] = 0x600000;
    v = o2n_record_view(t, r, read_pair);
    assert(v.consistent && v.current == 0x600000 + 98 * 64 && v.index == 98);
    header[1]--;
    assert(!o2n_record_view(t, r, read_pair).consistent);
    stack[0] = 9;
    assert(!o2n_record_view(t, r, read_pair).header);
    readable = false;
    stack[0] = 7;
    v = o2n_record_view(t, r, read_pair);
    assert(v.valid && !v.header && !v.consistent);
    r[26] = r[27];
    assert(!o2n_record_view(t, r, read_pair).valid);
    r[26] = 1;
    assert(!o2n_record_view(t, r, read_pair).valid);
    r[26] = 0;
    r[25] = UINT64_MAX - 8;
    assert(!o2n_record_view(t, r, read_pair).valid);

    uint32_t patch[32] = {0};
    O2nRewriteTarget target = {.patch = patch, .patch_addr = 0x20000, .patch_cap = 13};
    char err[128];
    assert(!o2n_hook_install_zero_probe(image, sizeof(image), 0x10000, &target, 4, 3, 0x40000,
                                         21, err, sizeof(err)) && !target.patch_used);
    target.patch_cap = 32;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned reg = i ? t->object : t->index;
        unsigned off = i ? t->read : t->put;
        uint32_t *w = patch + target.patch_used;
        assert(o2n_hook_install_zero_probe(image, sizeof(image), 0x10000, &target, off, 3 + i,
                                            0x40000, reg, err, sizeof(err)));
        assert(w[0] == (0xb5000120u | reg) && w[1] == 0xd503201fu);
        assert(w[9] == (i ? t->read_word : t->put_word));
        assert(o2n_rd32(image + off) == (0x14000000u | ((0x10000 + i * 56 - off) >> 2)));
    }
    assert(target.patch_used == 28 && o2n_rd32(image + t->fault) == t->fault_word);
    puts("record trace: layout, bounds, build and instruction rejection, filtered probes passed");
}
