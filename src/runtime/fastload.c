#include "o2n/fastload.h"
#include "../../third_party/libdeflate/libdeflate.h"

uint64_t g_o2n_unlock_body, g_o2n_unpack_body;
static O2nFormatMatch format_match;
static uint32_t format_id;
static struct libdeflate_decompressor *slots[16];
static unsigned available;
static O2nFastStats stats;
#define FAST_ADD(field, n) __atomic_fetch_add(&stats.field, (n), __ATOMIC_RELAXED)

O2nFastStats o2n_fast_stats(void)
{
    return (O2nFastStats){
        .unlock_calls = __atomic_load_n(&stats.unlock_calls, __ATOMIC_RELAXED),
        .unlock_bytes = __atomic_load_n(&stats.unlock_bytes, __ATOMIC_RELAXED),
        .unlock_fallbacks = __atomic_load_n(&stats.unlock_fallbacks, __ATOMIC_RELAXED),
        .unpack_busy = __atomic_load_n(&stats.unpack_busy, __ATOMIC_RELAXED),
        .unpack_format = __atomic_load_n(&stats.unpack_format, __ATOMIC_RELAXED),
        .unpack_size = __atomic_load_n(&stats.unpack_size, __ATOMIC_RELAXED),
        .unpack_err = __atomic_load_n(&stats.unpack_err, __ATOMIC_RELAXED),
        .unpack_calls = __atomic_load_n(&stats.unpack_calls, __ATOMIC_RELAXED),
        .unpack_in_bytes = __atomic_load_n(&stats.unpack_in_bytes, __ATOMIC_RELAXED),
        .unpack_out_bytes = __atomic_load_n(&stats.unpack_out_bytes, __ATOMIC_RELAXED),
        .unpack_fallbacks = __atomic_load_n(&stats.unpack_fallbacks, __ATOMIC_RELAXED),
    };
}

void o2n_fast_init(O2nFormatMatch match, uint32_t id)
{
    /* Boot only. Slots live until process exit. */
    format_match = match;
    format_id = id;
    for (unsigned i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        if (!slots[i]) {
            slots[i] = libdeflate_alloc_decompressor();
        }
        if (slots[i]) {
            available |= 1u << i;
        }
    }
}

void o2n_fast_unlock(uint8_t *data, uint32_t size, const uint8_t *key)
{
    /* This ABI takes a fixed-size key by reference. w3 is unspecified. */
    FAST_ADD(unlock_calls, 1);
    if (!o2n_aes256_decrypt(data, size, key, 32)) {
        FAST_ADD(unlock_fallbacks, 1);
        ((O2nUnlock)(uintptr_t)g_o2n_unlock_body)(data, size, key);
    } else {
        FAST_ADD(unlock_bytes, size);
    }
}

bool o2n_fast_unpack(uint64_t format, void *dst, int32_t size, const void *src,
                     int32_t bytes, uint32_t flags, int32_t window)
{
    /* Match the game's name table, not just a stream header. Reject
       overlapping buffers so a failed decode leaves the source intact. */
    FAST_ADD(unpack_calls, 1);
    uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
    /* The verified zlib path ignores w5. Delegate all flagged requests. */
    if (!d || !s || size <= 0 || bytes <= 0 ||
        (d < s ? s - d < (unsigned)size : d - s < (unsigned)bytes)) {
        FAST_ADD(unpack_size, 1);
    } else if (flags || (window && window != 15 && window != -15) ||
               format >> 32 || !format_match || !format_match((uint32_t)format, format_id)) {
        FAST_ADD(unpack_format, 1);
    } else {
        unsigned mask = __atomic_load_n(&available, __ATOMIC_RELAXED);
        while (mask) {
            unsigned i = __builtin_ctz(mask), bit = 1u << i;
            if (!__atomic_compare_exchange_n(&available, &mask, mask ^ bit, false,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                continue;
            }
            /* NULL output count requires exactly size bytes. */
            enum libdeflate_result result = window < 0 ?
                libdeflate_deflate_decompress(slots[i], src, bytes, dst, size, NULL) :
                libdeflate_zlib_decompress(slots[i], src, bytes, dst, size, NULL);
            __atomic_fetch_or(&available, bit, __ATOMIC_RELEASE);
            if (result == LIBDEFLATE_SUCCESS) {
                FAST_ADD(unpack_in_bytes, bytes);
                FAST_ADD(unpack_out_bytes, size);
                return true;
            }
            if (result == LIBDEFLATE_SHORT_OUTPUT || result == LIBDEFLATE_INSUFFICIENT_SPACE) {
                FAST_ADD(unpack_size, 1);
            } else {
                FAST_ADD(unpack_err, 1);
            }
            goto fallback;
        }
        FAST_ADD(unpack_busy, 1);
    }
fallback:
    FAST_ADD(unpack_fallbacks, 1);
    return ((O2nUnpack)(uintptr_t)g_o2n_unpack_body)(format, dst, size, src, bytes, flags, window);
}
