#include <assert.h>

#include "o2n/nvn_abi.h"
#include "o2n/vdec_native.h"

_Static_assert(offsetof(NvnNativeImageBuilder, dev) == 0x00, "device offset");
_Static_assert(offsetof(NvnNativeImageBuilder, handle) == 0x08, "handle offset");
_Static_assert(offsetof(NvnNativeImageBuilder, perm) == 0x0C, "permission offset");
_Static_assert(offsetof(NvnNativeImageBuilder, format) == 0x10, "format offset");
_Static_assert(sizeof(NvnNativeImageBuilder) == 0x14, "builder size");
_Static_assert(sizeof(NvnNativeImage) <= 0x1A0, "image size");

int main(void)
{
    uint32_t pool_id, slot;
    assert(o2n_vd_native_encode(1, 0) == 0x4F320100u);
    assert(o2n_vd_native_encode(64, 63) == 0x4F32403Fu);
    for (uint32_t pool = 1; pool <= 64; pool++) {
        for (uint32_t index = 0; index < 64; index++) {
            uint32_t handle = o2n_vd_native_encode(pool, index);
            assert(o2n_vd_native_decode(handle, &pool_id, &slot));
            assert(pool_id == pool && slot == index);
        }
    }

    assert(!o2n_vd_native_encode(0, 0));
    assert(!o2n_vd_native_encode(65, 0));
    assert(!o2n_vd_native_encode(1, 64));
    assert(!o2n_vd_native_encode(257, 256));
    assert(!o2n_vd_native_decode(0, &pool_id, &slot));
    assert(!o2n_vd_native_decode(0x4F320000u, &pool_id, &slot));
    assert(!o2n_vd_native_decode(0x4F324100u, &pool_id, &slot));
    assert(!o2n_vd_native_decode(0x4F320140u, &pool_id, &slot));
    assert(!o2n_vd_native_decode(0x4F330100u, &pool_id, &slot));
    return 0;
}
