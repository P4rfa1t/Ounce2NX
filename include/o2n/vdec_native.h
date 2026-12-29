#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_VD_NATIVE_MAGIC 0x4F320000u
#define O2N_VD_POOL_MAX_SLOTS 64u

static inline uint32_t o2n_vd_native_encode(uint32_t pool_id, uint32_t slot)
{
    if (!pool_id || pool_id > 64u || slot >= O2N_VD_POOL_MAX_SLOTS) {
        return 0;
    }
    return O2N_VD_NATIVE_MAGIC | ((pool_id & 0xFFu) << 8) | (slot & 0xFFu);
}

static inline bool o2n_vd_native_decode(uint32_t handle, uint32_t *pool_id, uint32_t *slot)
{
    uint32_t pool = (handle >> 8) & 0xFFu;
    uint32_t index = handle & 0xFFu;
    if ((handle & 0xFFFF0000u) != O2N_VD_NATIVE_MAGIC || !pool || pool > 64u ||
        index >= O2N_VD_POOL_MAX_SLOTS) {
        return false;
    }
    *pool_id = pool;
    *slot = index;
    return true;
}
