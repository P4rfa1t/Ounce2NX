#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/cardstore.h"
#include "o2n/codec.h"
#include "o2n/ownpack.h"

static _Alignas(O2N_GB_CHUNK) uint8_t target[O2N_GB_CHUNK];
static uint8_t original[O2N_GB_CHUNK], shared[O2N_GB_CHUNK], fault[O2N_GB_CHUNK];
static uint8_t packed[O2N_GB_CHUNK];
static uint16_t table[1u << O2N_LZ4_HASH_LOG];
static uint64_t bits;
static uint32_t word, *leaf = &word;
static bool held, armed, can_arm, card_ok;
static unsigned normal_maps, fault_maps, dropped, writes, retries;
static uint32_t map_result;

static bool hold(void)
{
    assert(!held);
    held = true;
    return true;
}

static bool arm(void)
{
    assert(held);
    return armed = can_arm;
}

static uint32_t map(uint64_t at, uint64_t size)
{
    assert(held && armed && at == (uintptr_t)target && size == sizeof(target));
    if (!map_result) {
        memset(target, 0, sizeof(target));
    }
    return map_result;
}

static uint32_t ordinary_map(uint64_t at, uint64_t size)
{
    normal_maps++;
    return map(at, size);
}

static uint32_t fault_map(uint64_t at, uint64_t size)
{
    fault_maps++;
    return map(at, size);
}

static uint32_t retry(uint32_t rc, uint32_t *visit)
{
    assert(!held && !armed && rc == O2N_COMMIT_RC_NOMEM);
    retries++;
    (*visit)++;
    map_result = 0;
    return 0;
}

static void flush(uint64_t at, uint64_t size)
{
    assert(held && armed && at == (uintptr_t)target && size == sizeof(target));
    assert(word == O2N_OWN_BUSY && !memcmp(target, original, sizeof(target)));
    writes++;
}

static void release(void)
{
    assert(held);
    held = armed = false;
}

static void wait(void)
{
    abort();
}

static const uint8_t *at(uint32_t value)
{
    assert(value == 1 && !held);
    return packed;
}

static bool load(uint32_t value, uint8_t *out)
{
    assert(o2n_card_word(value) && !held);
    memset(out, 0x66, sizeof(target));
    if (card_ok) {
        memcpy(out, original, sizeof(target));
    }
    return card_ok;
}

static void drop(uint32_t value)
{
    assert(value && word == O2N_OWN_BUSY && !held);
    dropped++;
}

static const O2nOwnOps ops = {
    .map = ordinary_map, .fault_map = fault_map, .fault_retry = retry,
    .flush = flush, .hush = hold, .arm_hold = arm, .unhush = release,
    .wait = wait, .at = at, .load = load, .drop = drop,
};

static O2nGiveback gb;
static O2nOwnPack pack = {
    .g = &gb, .ops = &ops, .leaf = &leaf, .tops = 1, .ent = fault, .sh = shared,
};

static void reset(uint32_t source)
{
    assert(!held && !armed);
    memset(target, 0x19, sizeof(target));
    normal_maps = fault_maps = dropped = writes = retries = 0;
    bits = 0;
    assert(o2n_gb_init(&gb, (uintptr_t)target, sizeof(target), &bits));
    o2n_gb_mark(&gb, 0);
    word = source;
    pack.now = 1;
    can_arm = true;
    map_result = 0;
}

static void unchanged(uint32_t source)
{
    assert(word == source && pack.now == 1 && bits == 1);
    assert(!dropped && !writes && !held && !armed && !pack.sh_lock);
    for (size_t i = 0; i < sizeof(target); i++) {
        assert(target[i] == 0x19);
    }
}

int main(void)
{
    memset(original, 0x7b, sizeof(original));
    size_t n = o2n_lz4_compress(original, sizeof(original), packed + 2, O2N_OWN_CAP, table);
    assert(n > 0);

    reset(1);
    assert(o2n_own_unpack(&pack, 0) == O2N_OWN_RC_DECODE);
    unchanged(1);
    assert(!normal_maps && !fault_maps);

    packed[0] = 1;
    reset(1);
    assert(o2n_own_unpack_shared(&pack, 0) == O2N_OWN_RC_DECODE);
    unchanged(1);
    assert(!normal_maps && !fault_maps);

    reset(O2N_CARD_WORD);
    assert(o2n_own_fault(&pack, 0) == O2N_OWN_RC_DECODE);
    unchanged(O2N_CARD_WORD);
    assert(!normal_maps && !fault_maps);

    packed[0] = (uint8_t)n;
    packed[1] = (uint8_t)(n >> 8);
    reset(1);
    can_arm = false;
    assert(o2n_own_fault(&pack, 0) == O2N_OWN_RC_LATER);
    unchanged(1);
    assert(!normal_maps && !fault_maps);
    assert(o2n_own_unpack_shared(&pack, 0) == O2N_COMMIT_RC_LIMIT);
    unchanged(1);

    reset(1);
    map_result = O2N_COMMIT_RC_LIMIT;
    assert(o2n_own_unpack(&pack, 0) == O2N_COMMIT_RC_LIMIT);
    unchanged(1);
    assert(normal_maps == 1 && !fault_maps);

    reset(1);
    map_result = O2N_COMMIT_RC_NOMEM;
    assert(!o2n_own_fault(&pack, 0));
    assert(!word && !bits && !pack.now && pack.touched == 1);
    assert(fault_maps == 2 && retries == 1 && writes == 1 && dropped == 1);

    reset(O2N_CARD_WORD);
    card_ok = true;
    assert(!o2n_own_unpack(&pack, 0));
    assert(!word && !bits && !pack.now && pack.back == 1);
    assert(normal_maps == 1 && writes == 1 && dropped == 1);
    return 0;
}
