#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef void (*O2nUnlock)(uint8_t *, uint32_t, const uint8_t *);
typedef bool (*O2nUnpack)(uint64_t, void *, int32_t, const void *, int32_t, uint32_t, int32_t);
typedef bool (*O2nFormatMatch)(uint32_t, uint32_t);

extern uint64_t g_o2n_unlock_body, g_o2n_unpack_body;
bool o2n_aes256_selftest(void);
bool o2n_aes256_decrypt(uint8_t *data, uint32_t size, const uint8_t *key, uint32_t key_size);
void o2n_fast_unlock(uint8_t *data, uint32_t size, const uint8_t *key);
/* Cumulative attempts and fallbacks. Bytes count successful fast paths only. */
typedef struct {
    uint64_t unlock_calls, unlock_bytes, unlock_fallbacks;
    uint64_t unpack_busy, unpack_format, unpack_size, unpack_err;
    uint64_t unpack_calls, unpack_in_bytes, unpack_out_bytes, unpack_fallbacks;
} O2nFastStats;

O2nFastStats o2n_fast_stats(void);
void o2n_fast_init(O2nFormatMatch match, uint32_t id);
bool o2n_fast_unpack(uint64_t format, void *dst, int32_t size, const void *src,
                     int32_t bytes, uint32_t flags, int32_t window);
