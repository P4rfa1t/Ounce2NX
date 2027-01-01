#include "o2n/fastload.h"
#include "../third_party/libdeflate/libdeflate.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static unsigned calls, allocations;
static bool allow_slots;
static void *allocate_slot(size_t bytes)
{
    assert(bytes <= (512u << 10) / 16);
    allocations++;
    return allow_slots ? malloc(bytes) : NULL;
}

static bool fallback(uint64_t format, void *dst, int32_t n, const void *src,
                     int32_t bytes, uint32_t flags, int32_t window)
{
    assert(format && dst && n && src && bytes && (!flags || flags == 17 || flags == 0x80000000u) && window <= 31);
    calls++;
    return false;
}

static void unlock_fallback(uint8_t *data, uint32_t size, const uint8_t *key)
{
    assert(data && size == 31 && key);
}

static bool match(uint32_t format, uint32_t id)
{
    return format == 42 && id == 7;
}

int main(void)
{
    assert(o2n_aes256_selftest());
    /* NIST SP 800-38A F.1.6 */
    const uint8_t key[] = {
        0x60,0x3d,0xeb,0x10,0x15,0xca,0x71,0xbe,0x2b,0x73,0xae,0xf0,0x85,0x7d,0x77,0x81,
        0x1f,0x35,0x2c,0x07,0x3b,0x61,0x08,0xd7,0x2d,0x98,0x10,0xa3,0x09,0x14,0xdf,0xf4
    };
    uint8_t data[] = {
        0xf3,0xee,0xd1,0xbd,0xb5,0xd2,0xa0,0x3c,0x06,0x4b,0x5a,0x7e,0x3d,0xb1,0x81,0xf8,
        0x59,0x1c,0xcb,0x10,0xd4,0x10,0xed,0x26,0xdc,0x5b,0xa7,0x4a,0x31,0x36,0x28,0x70
    };
    const uint8_t plain[] = {
        0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a,
        0xae,0x2d,0x8a,0x57,0x1e,0x03,0xac,0x9c,0x9e,0xb7,0x6f,0xac,0x45,0xaf,0x8e,0x51
    };
    assert(!o2n_aes256_decrypt(data, 31, key, 32));
    assert(!o2n_aes256_decrypt(data, 32, key, 16));
    g_o2n_unlock_body = (uintptr_t)unlock_fallback;
    o2n_fast_unlock(data, 31, key);
    o2n_fast_unlock(data, 32, key);
    assert(!memcmp(data, plain, 32));

    uint8_t z[] = {0x78,0x9c,0xcb,0x48,0xcd,0xc9,0xc9,7,0,6,0x2c,2,0x15};
    g_o2n_unpack_body = (uintptr_t)fallback;
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 17, 0));
    libdeflate_set_memory_allocator(allocate_slot, free);
    o2n_fast_init(match, 7);
    assert(allocations == 16);
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 0, 0));
    assert(o2n_fast_stats().unpack_busy == 1);
    allow_slots = true;
    o2n_fast_init(match, 7);
    assert(allocations == 32);
    assert(!o2n_fast_unpack(42, z + 1, 5, z, sizeof(z), 0, 0));
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 0x80000000u, 0));
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 17, 0));
    assert(o2n_fast_unpack(42, data, 5, z, sizeof(z), 0, 0));
    assert(!memcmp(data, "hello", 5));
    memset(data, 0, 5);
    assert(o2n_fast_unpack(42, data, 5, z + 2, sizeof(z) - 6, 0, -15));
    assert(!memcmp(data, "hello", 5));
    assert(!o2n_fast_unpack(43, data, 5, z, sizeof(z), 0, 0));
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 0, 31));
    assert(!o2n_fast_unpack(42, data, 6, z, sizeof(z), 0, 15));
    z[12] ^= 1;
    assert(!o2n_fast_unpack(42, data, 5, z, sizeof(z), 0, 15));
    assert(calls == 9 && allocations == 32);
    O2nFastStats s = o2n_fast_stats();
    assert(s.unlock_calls == 2 && s.unlock_bytes == 32 && s.unlock_fallbacks == 1);
    assert(s.unpack_calls == 11 && s.unpack_fallbacks == 9);
    assert(s.unpack_busy == 1 && s.unpack_format == 5 && s.unpack_size == 2 && s.unpack_err == 1);
    assert(s.unpack_in_bytes == 20 && s.unpack_out_bytes == 10);

    /* A final stored block with LEN = 5 and its 16-bit complement. */
    uint8_t stored[] = {0x01, 0x05, 0x00, 0xfa, 0xff, 'h', 'e', 'l', 'l', 'o'};
    memset(data, 0, 5);
    assert(o2n_fast_unpack(42, data, 5, stored, sizeof(stored), 0, -15));
    assert(!memcmp(data, "hello", 5));
    stored[3] ^= 1;
    assert(!o2n_fast_unpack(42, data, 5, stored, sizeof(stored), 0, -15));
    return 0;
}
