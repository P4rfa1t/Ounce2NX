#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/codeblk.h"

/* The supervisor writes one 16-digit nonzero key per line. A torn final
   record, sign or trailing junk must never turn into a different key. */
static inline uint64_t o2n_shader_warm_key(const char *s)
{
    uint64_t key = 0;
    for (unsigned i = 0; i < 16; i++) {
        unsigned c = (unsigned char)*s++;
        if (c >= '0' && c <= '9') {
            c -= '0';
        } else if ((c | 32u) >= 'a' && (c | 32u) <= 'f') {
            c = (c | 32u) - 'a' + 10;
        } else {
            return 0;
        }
        key = (key << 4) | c;
    }
    if (*s == '\r') {
        s++;
    }
    return *s == '\n' && !s[1] ? key : 0;
}

#define O2N_WARM_MAX 2048u
#define O2N_WARM_RING_BYTES (64u << 10) /* power of two, holds all 17-byte records */
#define O2N_WARM_PER_FRAME 2u
#define O2N_WARM_BYTES (256u << 10)
#define O2N_WARM_SPARE (12u << 20)

/* Keep hash indices stable. Only the pending order changes when a shader
   is registered repeatedly or appears more than once in an older list. */
typedef struct {
    uint64_t keys[O2N_WARM_MAX];
    uint16_t slots[O2N_WARM_MAX * 2], order[O2N_WARM_MAX];
    uint8_t hits[O2N_WARM_MAX];
    uint32_t count, next;
} O2nShaderWarm;

static inline unsigned o2n_shader_warm_slot(const O2nShaderWarm *w, uint64_t key)
{
    const unsigned mask = O2N_WARM_MAX * 2 - 1;
    unsigned slot = (unsigned)(key ^ (key >> 32)) & mask;
    while (w->slots[slot] && w->keys[w->slots[slot] - 1] != key) {
        slot = (slot + 1) & mask;
    }
    return slot;
}

static inline void o2n_shader_warm_hit(O2nShaderWarm *w, unsigned id)
{
    if (id && w->hits[id - 1] < UINT8_MAX) {
        w->hits[id - 1]++;
    }
}

static inline bool o2n_shader_warm_add(O2nShaderWarm *w, uint64_t key)
{
    if (!key) {
        return false;
    }
    unsigned slot = o2n_shader_warm_slot(w, key);
    if (w->slots[slot] || w->count == O2N_WARM_MAX) {
        o2n_shader_warm_hit(w, w->slots[slot]);
        return false;
    }
    w->order[w->count] = (uint16_t)w->count;
    w->keys[w->count++] = key;
    w->slots[slot] = (uint16_t)w->count;
    return true;
}

/* First request in a frame follows first use. The second favors repeated
   demand, with ties in file order. Consume only after checking byte limits. */
static inline uint64_t o2n_shader_warm_pick(O2nShaderWarm *w, bool hot)
{
    if (w->next >= w->count) {
        return 0;
    }
    unsigned best = w->next;
    if (hot) {
        for (unsigned i = best + 1; i < w->count; i++) {
            if (w->hits[w->order[i]] > w->hits[w->order[best]]) {
                best = i;
            }
        }
    }
    uint16_t index = w->order[best];
    while (best > w->next) {
        w->order[best] = w->order[best - 1];
        best--;
    }
    w->order[best] = index;
    return w->keys[index];
}

/* The supervisor's log can drain every tick. Keep small shader file
   writes independent, with a two-second deadline for sparse records. */
#define O2N_SHADER_LIST_NS 2000000000ull
static inline bool o2n_shader_list_due(uint32_t bytes, uint32_t capacity, uint64_t age_ns,
                                       bool busy, bool final)
{
    return bytes && (final || bytes >= capacity / 2 ||
                     (!busy && (bytes >= capacity / 4 || age_ns >= O2N_SHADER_LIST_NS)));
}

/* A spare includes the unusable tail in need, just like a demand block. */
static inline bool o2n_shader_spare_fits(uint32_t size, uint32_t need)
{
    return need && need <= size && !(size % O2N_CODE_GRAIN);
}

static inline bool o2n_shader_warm_room(uint64_t heap, uint64_t used, uint64_t cost)
{
    return cost && cost <= O2N_WARM_BYTES && used <= heap && heap - used >= O2N_WARM_SPARE + cost;
}
