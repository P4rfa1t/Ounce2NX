#pragma once

#include "o2n/zram.h"

/* With the physical owner held, a live velocity hint may preallocate a
   spare even after the first store. Normal priming remains cold-start only. */
bool o2n_zram_prime_mode(O2nZram *z, uint64_t available, bool predictive);

static inline uint64_t o2n_zram_card_storage_bytes(uint64_t count, O2nCardLayout layout)
{
    if (layout != O2N_CARD_LAYOUT_LOG) {
        return o2n_zram_card_bytes(count);
    }
    return count && count <= O2N_ZRAM_MAX
               ? (offsetof(O2nZramCardStorage, links) + count * sizeof(O2nCardLink) + 4095) & ~4095ull
               : 0;
}

/* Keep early cold and half-pool fallback wakes. A full dynamic batch
   wakes either queue even if pressure changed after admission. */
static inline bool o2n_zram_raw_flush_due_limit(const O2nZramCard *card, unsigned batch_limit)
{
    if (!card || o2n_card_pending(card)) {
        return false;
    }
    unsigned cold = __atomic_load_n(&card->raw_flush_at, __ATOMIC_RELAXED);
    unsigned half = o2n_zram_raw_slots(card) / 2;
    if (cold > O2N_CARD_BATCH / 2) {
        cold = O2N_CARD_BATCH / 2;
    }
    unsigned wake = cold && cold < half ? cold : half;
    if (batch_limit && batch_limit < wake) {
        wake = batch_limit;
    }
    return __atomic_load_n(&card->raw_pending, __ATOMIC_RELAXED) >= wake;
}

static inline bool o2n_zram_raw_flush_due(const O2nZramCard *card)
{
    return o2n_zram_raw_flush_due_limit(card, 0);
}
