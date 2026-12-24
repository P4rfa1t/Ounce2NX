#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/rawgob.h"
#include "../src/runtime/nvn_range.h"
#include "../src/runtime/nvn_upload.h"

int main(void)
{
    O2nUploadRecord upload = {0x500000000, 0x600000000, 256, 3, 0};
    assert(o2n_upload_bytes(&upload) == 4096);
    assert(!o2n_upload_tiled_copy(&upload, 4096)); /* fill */
    upload.flags = 1;
    assert(o2n_upload_tiled_copy(&upload, o2n_upload_bytes(&upload)));
    upload.flags = 0x31;
    upload.count = 255;
    assert(o2n_upload_bytes(&upload) == 4092);
    assert(!o2n_upload_tiled_copy(&upload, 4092)); /* incomplete sector group */
    upload.flags = 0;
    assert(o2n_upload_bytes(&upload) == 1020);
    upload.count = 257;
    assert(o2n_upload_bytes(&upload) == 0);
    upload.src += 32;
    assert(!o2n_upload_tiled_copy(&upload, 512));

    /* Same-start expansion sorted longest first by raw_cmp. The old
       partial block must never shadow the last page of the larger one. */
    RawEnt ranges[] = {
        {0x1000000, 0x1400000, 0x500000000, 0},
        {0x1000000, 0x1200000, 0x600000000, 1},
    };
    assert(o2n_raw_disjoint(ranges, 2) == 1);
    assert(ranges[0].hi > 0x13f4000);
    assert(ranges[0].gpu + 0x13f4000 - ranges[0].lo == 0x5003f4000);

    RawEnt blocks[] = {
        {0, 0x10000, 0x5000d0000, 0},
        {0, 0x10000, 0x611d30000, 0},
        {0x568fa00000, 0x568fe00000, 0x7216e0000, 0},
        {0, 0x10000, 0x900000000, 0},
    };
    uint64_t bases[3];
    o2n_raw_windows(blocks, 4, bases);
    for (unsigned i = 0; i < 4; i++) {
        assert(blocks[i].win == i);
    }
    RawEnt expanded = blocks[2];
    assert(!o2n_raw_clip(&expanded, 2, 0));
    assert(o2n_raw_clip(&expanded, 3, 0));
    uint64_t delta = expanded.gpu - bases[2] - expanded.lo + (2ull << 32);
    uint64_t offset = 0x568fd31000 + delta;
    assert(offset >> 32 == 2 && bases[2] + (uint32_t)offset == 0x721a11000);
    assert(!o2n_raw_fits((RawEnt){0, 8192, bases[1] - 4096, 0}, bases[1]));
    assert(!o2n_raw_fits((RawEnt){0, 8192, bases[1] + 0xfffff000, 0}, bases[1]));

    uint64_t cpu, pitch, block;
    assert(o2n_upload_alias(0x100100, 512, 0x100000, 4096, &cpu));
    assert(o2n_upload_alias(0x200100, 512, 0x200000, 4096, &pitch));
    assert(o2n_upload_alias(0x300100, 512, 0x300000, 4096, &block));
    assert(!o2n_upload_alias(0x300f00, 512, 0x300000, 4096, &block));
    O2nUploadSpan a = {1, 7, cpu, 512}, b = {1, 7, block, 512};
    O2nUploadSpan image = {1, 7, pitch, 1024};
    assert(o2n_upload_overlap(a, b));
    assert(!o2n_upload_owner(a, image, false)); /* buffer before image creation */
    assert(o2n_upload_owner(a, image, true));
    b.offset += 512;
    assert(!o2n_upload_overlap(a, b) && o2n_upload_owner(b, image, true));
    b.offset++;
    assert(!o2n_upload_owner(b, image, true));
    image.serial++;
    assert(!o2n_upload_owner(a, image, true));
    assert(!o2n_upload_overlap(a, image));

    /* Physical pool order can be opposite to the contiguous view order. */
    O2nUploadSpan virtual_image = {16, 35, 0x11450000, 0x20000};
    O2nUploadSpan head = {16, 35, virtual_image.offset, 0x10000};
    O2nUploadSpan tail = {16, 35, virtual_image.offset + head.length, 0x10000};
    uint64_t end = virtual_image.offset;
    assert(!o2n_upload_extend(virtual_image, tail, &end));
    assert(o2n_upload_extend(virtual_image, head, &end));
    assert(!o2n_upload_extend(virtual_image, head, &end));
    tail.serial++;
    assert(!o2n_upload_extend(virtual_image, tail, &end));
    tail.serial--;
    assert(o2n_upload_extend(virtual_image, tail, &end));
    assert(end == virtual_image.offset + virtual_image.length);

    uint32_t storage[128], expected[128], via_cpu[128];
    for (uint32_t y = 0; y < 8; y++) {
        for (uint32_t x = 0; x < 64; x += 4) {
            uint32_t common = ((x & 32u) << 3) + ((y & 4u) << 5) +
                              ((y & 1u) << 4) + (x & 15u);
            uint32_t sw2 = common + ((x & 16u) << 2) + ((y & 2u) << 4);
            uint32_t maxwell = common + ((x & 16u) << 1) + ((y & 2u) << 5);
            storage[sw2 / 4] = expected[maxwell / 4] = 1 + x + 64 * y;
        }
    }
    memcpy(via_cpu, storage, sizeof(storage));
    /* The compute shader assigns one invocation to each pair of words. */
    for (uint32_t group = 0; group < 4; group++) {
        for (uint32_t lane = 0; lane < 8; lane++) {
            uint32_t i = 32 * group + lane, a = storage[i + 8];
            storage[i + 8] = storage[i + 16];
            storage[i + 16] = a;
        }
    }
    o2n_rawgob_swap((uint8_t *)via_cpu, sizeof(via_cpu));
    assert(memcmp(storage, expected, sizeof(storage)) == 0);
    assert(memcmp(via_cpu, expected, sizeof(via_cpu)) == 0);
    return 0;
}
