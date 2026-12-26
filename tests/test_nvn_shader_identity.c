#include <assert.h>
#include <string.h>

#include "nvn_shader_identity.h"

int main(void)
{
    uint8_t cs[0xbc] = {0};
    cs[0x56] = 5;
    cs[0x58] = 8;
    assert(o2n_shader_variant(cs, sizeof(cs), false) == 0xe698f50880b2a7adull);
    assert(!o2n_shader_variant(cs, 0x58, false));
    cs[0x56] = 0;
    cs[0x5a] = 1;
    assert(o2n_shader_variant(cs, sizeof(cs), true) == 0xc25b167fe09ee747ull);
    uint64_t off;
    assert(o2n_shader_offset(0x1100, 256, 0x1000, 512, 4096, 4608, &off));
    assert(off == 4352);
    assert(!o2n_shader_offset(0x1100, 257, 0x1000, 512, 4096, 4608, &off));
    assert(!o2n_shader_offset(0xfff, 1, 0x1000, 512, 0, 512, &off));
    assert(!o2n_shader_offset(UINT64_MAX, 16, 1, 512, 0, 512, &off));
    assert(!o2n_shader_offset(0x1000, 1, 0x1000, 512, UINT64_MAX, 512, &off));

    const O2nShaderCacheEntry old = {.data = 0x1100, .head = 123, .ncode = 128, .serial = 7};
    assert(o2n_shader_matches(&old, 0x1100, 128, 123, 7));
    assert(!o2n_shader_matches(&old, 0x1100, 128, 123, 8));
    assert(!o2n_shader_matches(&old, 0x1100, 128, 124, 7));

    uint8_t ctl[88] = {0}, upload[128], saved[128];
    ctl[48] = sizeof(ctl);
    for (unsigned i = 0; i < sizeof(upload); i++) {
        upload[i] = (uint8_t)i;
    }
    o2n_memcpy(saved, upload, sizeof(saved));
    uint64_t key = o2n_shader_hash(ctl, saved, sizeof(saved));
    assert(key == 0xfee226fc640edf94ull);
    memset(upload, 0xff, 64);
    assert(o2n_shader_hash(ctl, upload, sizeof(upload)) != key);
    assert(o2n_shader_hash(ctl, saved, sizeof(saved)) == key);

    O2nShaderIdentity index[3] = {0};
    o2n_sha256(ctl, sizeof(ctl), index[1].digest);
    index[1].key = key;
    assert(o2n_shader_lookup(index, 2, index[1].digest) == key);
    index[2] = index[1];
    assert(!o2n_shader_lookup(index, 3, index[1].digest));
    ctl[84]++;
    uint8_t digest[32];
    o2n_sha256(ctl, sizeof(ctl), digest);
    assert(!o2n_shader_lookup(index, 2, digest));
    return 0;
}
