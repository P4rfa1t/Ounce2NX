#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/rawgob.h"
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
