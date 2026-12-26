#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "o2n/codec.h"
#include "o2n/nvn_pack.h"
#include "o2n/util.h"

typedef struct {
    uint64_t data, head, key;
    uint64_t cpu; /* Nonzero only for memory eligible for giveback. */
    uint32_t ncode, serial;
} O2nShaderCacheEntry;

static inline bool o2n_shader_matches(const O2nShaderCacheEntry *entry, uint64_t data,
                                      uint32_t size, uint64_t head, uint32_t serial)
{
    return serial && entry->serial == serial && entry->data == data &&
           entry->ncode == size && entry->head == head;
}

/* GPU spans can be partial mappings of a larger CPU pool. */
static inline bool o2n_shader_offset(uint64_t gpu, uint64_t size, uint64_t base,
                                     uint64_t length, uint64_t offset, uint64_t pool,
                                     uint64_t *out)
{
    if (!base || !size || gpu < base || size > length || gpu - base > length - size ||
        offset > pool || length > pool - offset) {
        return false;
    }
    *out = offset + (gpu - base);
    return true;
}

/* Match variant_tag in o2n_shextract. The control snapshot outlives the RPC. */
static inline uint64_t o2n_shader_variant(const uint8_t *ctl, uint32_t len, bool geometry)
{
    uint8_t fields[30], digest[32];
    unsigned n;
    if (len >= 0xbc && ctl[0x56] == 5) {
        fields[0] = 'C';
        o2n_memcpy(fields + 1, ctl + 0x58, 20);
        o2n_memcpy(fields + 21, ctl + 0xa9, 2);
        o2n_memcpy(fields + 23, ctl + 0xb1, 5);
        o2n_memcpy(fields + 28, ctl + 0xba, 2);
        n = 30;
    } else if (geometry && len > 0x5a) {
        fields[0] = 'G';
        fields[1] = !!ctl[0x5a];
        n = 2;
    } else {
        return 0;
    }
    o2n_sha256(fields, n, digest);
    uint64_t tag = 0;
    for (unsigned i = 0; i < 8; i++) {
        tag = tag << 8 | digest[i];
    }
    return tag;
}

/* Match the control header written by o2n_placeholders.py. */
static inline void o2n_shader_head(uint8_t head[0x48], const uint8_t *ctl)
{
    o2n_memcpy(head, ctl, 0x48);
    o2n_memset(head + 0x30, 0, 4);
}

static inline uint64_t o2n_nvn_control_hash(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}

static inline uint64_t o2n_shader_hash(const uint8_t *ctl, const void *code, uint32_t size)
{
    uint8_t head[0x48], md[32];
    o2n_shader_head(head, ctl);
    O2nSha256 h;
    o2n_sha256_init(&h);
    o2n_sha256_update(&h, head, sizeof(head));
    o2n_sha256_update(&h, code, size);
    o2n_sha256_final(&h, md);
    uint64_t key = 0;
    for (unsigned i = 0; i < 8; i++) {
        key = key << 8 | md[i];
    }
    return key;
}

/* Registration receives the normalized snapshot from ctl_hashes. Resolve
   the original key before the caller applies any stage variant tag. */
static inline uint64_t o2n_shader_registration_key(const uint8_t head[0x48], const uint8_t *code,
                                                   uint32_t size, uint32_t constants)
{
    uint64_t key;
    uint32_t room = constants < size ? constants : size;
    if (o2n_placeholder_key(code, room, o2n_nvn_control_hash(head, 0x48), &key) > 0) {
        return key;
    }
    return o2n_shader_hash(head, code, size);
}

typedef struct {
    uint8_t digest[32];
    uint64_t key;
} O2nShaderIdentity;

static inline uint64_t o2n_shader_lookup(const O2nShaderIdentity *index, uint32_t count,
                                         const uint8_t digest[32])
{
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (o2n_memcmp(index[mid].digest, digest, 32) < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == count || o2n_memcmp(index[lo].digest, digest, 32) ||
        (lo + 1 < count && !o2n_memcmp(index[lo + 1].digest, digest, 32))) {
        return 0;
    }
    return index[lo].key;
}
