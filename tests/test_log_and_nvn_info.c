#include <assert.h>
#include <deko3d.h>
#include <stdio.h>
#include <string.h>

#include "o2n/log.h"
#include "o2n/nvn_fmt.h"
#include "o2n/nvn_vmap.h"

typedef struct {
    char lines[32][64];
    size_t count;
    int extra_on_first;
} Capture;

static void capture_sink(void *ctx, const char *line, size_t len)
{
    Capture *cap = (Capture *)ctx;
    if (cap->extra_on_first > 0) {
        int n = cap->extra_on_first;
        cap->extra_on_first = 0;
        for (int i = 0; i < n; i++) {
            O2N_INFO("mid %d", i);
        }
    }
    assert(cap->count < 32);
    assert(len < sizeof(cap->lines[0]));
    memcpy(cap->lines[cap->count], line, len);
    cap->lines[cap->count][len] = '\0';
    cap->count++;
}

int main(void)
{
    assert(o2n_copy_extent(8, 8, 2, 4, 4, 16, 48, 128) == 208);
    assert(!o2n_copy_extent(8, 8, 2, 4, 4, 16, INT64_MAX, 128));
    assert(!o2n_copy_extent(4, INT32_MAX, INT32_MAX, 1, 1, 4, UINT32_MAX, 0));
    /* A hole, two adjacent requests, a split physical run and a new kind. */
    const uint8_t wanted[] = {0, 0xc3, 0xc3, 0x46, 0};
    assert(o2n_vmap_kind_end(wanted, 0, 5) == 1);
    assert(o2n_vmap_kind_end(wanted, 1, 2) == 2);
    assert(o2n_vmap_kind_end(wanted, 1, 5) == 3);
    assert(o2n_vmap_kind_end(wanted, 3, 5) == 4);
    static const struct {
        uint32_t format, image, bytes, side;
    } colors[] = {
        {0x01, DkImageFormat_R8_Unorm, 1, 1},
        {0x05, DkImageFormat_R16_Float, 2, 1},
        {0x34, DkImageFormat_ZF32, 4, 1},
        {0x25, DkImageFormat_RGBA8_Unorm, 4, 1},
        {0x29, DkImageFormat_RGBA16_Float, 8, 1},
        {0x2a, DkImageFormat_RGBA16_Unorm, 8, 1},
        {0x38, DkImageFormat_RGBA8_Unorm_sRGB, 4, 1},
        {0x3b, DkImageFormat_RGB5A1_Unorm, 2, 1},
        {0x3d, DkImageFormat_RGB10A2_Unorm, 4, 1},
        {0x3f, DkImageFormat_RG11B10_Float, 4, 1},
        {0x4d, DkImageFormat_RGBA_BC7_Unorm, 16, 4},
        {0x4e, DkImageFormat_RGBA_BC7_Unorm_sRGB, 16, 4},
        {0x4f, DkImageFormat_RGBA_BC6H_SF16_Float, 16, 4},
        {0x50, DkImageFormat_RGBA_BC6H_UF16_Float, 16, 4},
        {0x9a, DkImageFormat_BGRA8_Unorm, 4, 1},
    };
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
        const O2nNvnFormat *fmt = o2n_nvn_format(colors[i].format);
        uint32_t w, h;
        assert(fmt && fmt->image == colors[i].image);
        assert(o2n_dk_format_block(fmt->image, &w, &h) == colors[i].bytes);
        assert(w == colors[i].side && h == colors[i].side);
    }

    int32_t v = 0;
    assert(o2n_nvn_device_info(0, &v) && v == 231);
    assert(o2n_nvn_device_info(1, &v) && v >= 39);
    assert(o2n_nvn_device_info(0x04, &v) && v == 256);
    assert(o2n_nvn_device_info(0x2d, &v) && v == 2048);
    assert(o2n_nvn_device_info(0x3d, &v) && v == 16384);
    assert(o2n_nvn_device_info(0x40, &v) && v == 16384);
    assert(o2n_nvn_device_info(0x4b, &v) && v == 0);
    assert(o2n_nvn_device_info(0x67, &v) && v == 256);
    unsigned alignment = (unsigned)v;
    assert(((257u + alignment - 1) & -alignment) == 512u);
    assert(((256u + alignment - 1) & -alignment) == 256u);
    assert(o2n_nvn_device_info(0x3a, &v));
    assert(v == (int32_t)O2N_VMAP_PAGE && v == 65536);
    assert(o2n_nvn_device_info(0x74, &v) && v == 0);
    v = -1;
    assert(o2n_nvn_device_info(0x7a, &v) && v == 0);
    assert(!o2n_nvn_device_info(UINT32_MAX, &v));
    assert(o2n_nvn_device_info(0x85, &v));
    assert(v == 32);

    o2n_log_set_level(O2N_LOG_INFO);
    for (int i = 0; i < 6; i++) {
        O2N_INFO("msg %d", i);
    }

    Capture cap = {.extra_on_first = 3};
    assert(o2n_log_drain(capture_sink, &cap, 0) == 0);

    size_t n1 = o2n_log_drain(capture_sink, &cap, 4);
    assert(n1 == 4);
    assert(cap.count == 4);
    assert(strcmp(cap.lines[0], "I msg 0") == 0);
    assert(strcmp(cap.lines[3], "I msg 3") == 0);

    /* Snapshot semantics: a batch larger than remaining must include the
       later records in order on the next drain without corruption. */
    size_t n2 = o2n_log_drain(capture_sink, &cap, 16);
    assert(n2 == 5);
    assert(cap.count == 9);
    assert(strcmp(cap.lines[4], "I msg 4") == 0);
    assert(strcmp(cap.lines[5], "I msg 5") == 0);
    assert(strcmp(cap.lines[6], "I mid 0") == 0);
    assert(strcmp(cap.lines[8], "I mid 2") == 0);
    assert(o2n_log_drain(capture_sink, &cap, 16) == 0);

    /* Wraparound beyond 8192 slots updates dropped count cleanly. */
    for (int i = 0; i < 9000; i++) {
        O2N_INFO("flood %d", i);
    }
    assert(o2n_log_dropped() == 0);
    Capture drop_cap = {0};
    size_t n3 = o2n_log_drain(capture_sink, &drop_cap, 2);
    assert(n3 == 2);
    assert(o2n_log_dropped() == 9000u - 8192u);
    assert(strstr(drop_cap.lines[0], "I flood 808") != NULL);
    return 0;
}
