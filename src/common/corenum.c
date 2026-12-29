/*
 * The game's core numbers (o2n/corenum.h): the parts that change them. Runs
 * on game threads: see the rules in gate.h.
 */

#include "o2n/corenum.h"

#include "o2n/log.h"

/* The thread's place, or top; *room gets the first free one, or top. */
static uint32_t find(const O2nCoreNums *t, uint64_t id, uint32_t *room)
{
    const uint32_t n = t->top;
    *room = n;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t w = t->place[i];
        if (!w) {
            *room = *room < n ? *room : i;
        } else if (w >> 8 == id) {
            return i;
        }
    }
    return n;
}

static void give_back(O2nCoreNums *t, uint32_t i)
{
    __atomic_store_n(&t->place[i], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&t->now, t->now - 1, __ATOMIC_RELAXED);
}

static void give(O2nCoreNums *t, uint32_t i, uint64_t w)
{
    __atomic_store_n(&t->place[i], w, __ATOMIC_RELAXED);
    if (i == t->top) {
        __atomic_store_n(&t->top, i + 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&t->given, t->given + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&t->now, t->now + 1, __ATOMIC_RELAXED);
    if (t->now > t->most) {
        __atomic_store_n(&t->most, t->now, __ATOMIC_RELAXED);
    }
}

static bool has_ended(const O2nCoreNums *t, uint64_t id)
{
    for (uint32_t i = 0; i < O2N_CORENUM_SLOTS; i++) {
        if (t->ended[i] == id) {
            return true;
        }
    }
    return false;
}

void o2n_corenum_set(O2nCoreNums *t, uint64_t id, int32_t core)
{
    const uint64_t w = core >= 3 && core < 64 ? id << 8 | (uint32_t)core : 0;
    bool told = true;
    o2n_spin_lock(&t->lock);
    uint32_t room;
    const uint32_t at = find(t, id, &room);
    if (at < t->top) {
        if (w) {
            __atomic_store_n(&t->place[at], w, __ATOMIC_RELAXED);
        } else {
            give_back(t, at);
        }
    } else if (w && !has_ended(t, id)) {
        if (room < O2N_CORENUM_MAX) {
            give(t, room, w);
        } else {
            told = t->left_out != 0;
            __atomic_store_n(&t->left_out, t->left_out + 1, __ATOMIC_RELAXED);
        }
    }
    o2n_spin_unlock(&t->lock);
    if (!told) {
        O2N_ERR("core numbers: all %u places are taken: thread %lu, which the game pinned to core "
                "%d, and later ones get the console's core number, so threads the game keeps "
                "apart may share data",
                O2N_CORENUM_MAX, (unsigned long)id, core);
    }
}

void o2n_corenum_end(O2nCoreNums *t, uint64_t id, uint64_t tls, uint32_t slot)
{
    const uint64_t key = tls >> 9;
    uint64_t *kept = &t->ids[key % O2N_CORENUM_IDS];
    uint64_t e = __atomic_load_n(kept, __ATOMIC_RELAXED);
    if (e >> 32 == key) {
        /* Another thread may have put its own there since. */
        __atomic_compare_exchange_n(kept, &e, 0, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    o2n_spin_lock(&t->lock);
    if (slot < O2N_CORENUM_SLOTS) {
        t->ended[slot] = id;
    }
    uint32_t room;
    const uint32_t at = find(t, id, &room);
    if (at < t->top) {
        give_back(t, at);
    }
    o2n_spin_unlock(&t->lock);
}
