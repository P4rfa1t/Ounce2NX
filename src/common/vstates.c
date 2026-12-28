#include "o2n/vstates.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "o2n/spin.h"

O2nVstate g_o2n_vstates[O2N_VSTATES];

/* Their numbers by a hash of the words, open addressing: 0 free. Written
   under the lock, once the state is; read without it. */
#define SLOTS (2u * O2N_VSTATES)
static _Atomic uint16_t g_slot[SLOTS];
static _Atomic uint32_t g_last; /* the last number given */
static O2nSpin g_lock = O2N_SPIN_INIT;

/* The number last found for the words at an address: a game binds the same
   few arrays over and over. Only a guess: the words are compared. */
#define HINTS 256u
static _Atomic uint16_t g_hint[HINTS];

typedef uint64_t Pair __attribute__((vector_size(16), aligned(4), may_alias));

/* Whether the state holds these n words. */
static inline bool same(const O2nVstate *s, const uint32_t *w, uint32_t n)
{
    if (s->n != n) {
        return false;
    }
    Pair d = {0, 0};
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        d |= *(const Pair *)(const void *)(s->w + i) ^ *(const Pair *)(const void *)(w + i);
    }
    uint32_t e = 0;
    for (; i < n; i++) {
        e |= s->w[i] ^ w[i];
    }
    return !(d[0] | d[1] | e);
}

static uint32_t hash(const uint32_t *w, uint32_t n)
{
    uint64_t h = n;
    for (uint32_t i = 0; i < n; i++) {
        h = (h ^ w[i]) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return (uint32_t)h;
}

/* The number at the words' place in the table, 0 none; *at: the slot where
   the search ended. The table is never more than half full. */
static uint32_t find(const uint32_t *w, uint32_t n, uint32_t *at)
{
    for (uint32_t i = hash(w, n);; i++) {
        const uint32_t id = atomic_load_explicit(&g_slot[i % SLOTS], memory_order_acquire);
        if (!id || same(&g_o2n_vstates[id], w, n)) {
            *at = i % SLOTS;
            return id;
        }
    }
}

static uint32_t add(const uint32_t *w, uint32_t n)
{
    o2n_spin_lock(&g_lock);
    uint32_t at;
    uint32_t id = find(w, n, &at); /* another thread may have */
    const uint32_t last = atomic_load_explicit(&g_last, memory_order_relaxed);
    if (!id && last + 1 < O2N_VSTATES) {
        id = last + 1;
        memcpy(g_o2n_vstates[id].w, w, n * sizeof(w[0]));
        g_o2n_vstates[id].n = n;
        atomic_store_explicit(&g_last, id, memory_order_relaxed);
        atomic_store_explicit(&g_slot[at], (uint16_t)id, memory_order_release);
    }
    o2n_spin_unlock(&g_lock);
    return id;
}

uint32_t o2n_vstate_id(const uint32_t *w, uint32_t n)
{
    if (!n || n > O2N_VSTATE_WORDS) {
        return 0;
    }
    _Atomic uint16_t *hint =
        &g_hint[(uint32_t)(((uint64_t)(uintptr_t)w >> 2) * 0x9E3779B97F4A7C15ull >> 56)];
    uint32_t id = atomic_load_explicit(hint, memory_order_acquire);
    if (id && same(&g_o2n_vstates[id], w, n)) {
        return id;
    }
    uint32_t at;
    id = find(w, n, &at);
    if (!id && atomic_load_explicit(&g_last, memory_order_relaxed) + 1 < O2N_VSTATES) {
        id = add(w, n);
    }
    if (id) {
        atomic_store_explicit(hint, (uint16_t)id, memory_order_release);
    }
    return id;
}
