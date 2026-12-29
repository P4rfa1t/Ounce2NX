#pragma once

#include "o2n/zram.h"

#define O2N_CARD_RAW_EXTRA 32u
#define O2N_CARD_RAW_RESERVE 12u

/* Boot-only setup for the physical pool. The transfer covers a prefix of
   the slab indices at a separate address for the lifetime of the process. */
void o2n_zram_applet_setup(O2nZram *z, uint64_t base, uint64_t bytes);
uint64_t o2n_zram_applet_bytes(const O2nZram *z);

#ifdef __SWITCH__
#include "o2n/lend.h"
uint64_t o2n_zram_lend(const O2nLendPlace *places, uint32_t count, uint32_t applet_mib);
#endif

/* With the physical owner held, a live velocity hint may preallocate a
   spare even after the first store. Normal priming remains cold-start only. */
bool o2n_zram_prime_mode(O2nZram *z, uint64_t available, bool predictive);

/* Log-layout cards can map extra staging alongside their link index.
   The smaller card layout still works with separately allocated links. */
typedef struct {
    O2nZramCard card;
    uint32_t raw_id[O2N_CARD_RAW_EXTRA];
    uint8_t raw[O2N_CARD_RAW_EXTRA][O2N_CARDLOG_SLOT];
    O2nCardLink links[];
} O2nZramCardStorage;

static inline uint64_t o2n_zram_card_storage_bytes(uint64_t count, O2nCardLayout layout)
{
    if (layout != O2N_CARD_LAYOUT_LOG) {
        return o2n_zram_card_bytes(count);
    }
    return count && count <= O2N_ZRAM_MAX
               ? (offsetof(O2nZramCardStorage, links) + count * sizeof(O2nCardLink) + 4095) & ~4095ull
               : 0;
}

static inline unsigned o2n_zram_raw_slots(const O2nZramCard *card)
{
    /* The extended initializer places the link index after the extra
       staging storage. Ordinary cards have a separate link index. */
    uintptr_t links = (uintptr_t)card + offsetof(O2nZramCardStorage, links);
    return (uintptr_t)card->links == links ? O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA : O2N_CARD_BATCH;
}

/* The supervisor can dispatch a partial batch between reclaim pauses. */
static inline bool o2n_zram_raw_flush_due(const O2nZramCard *card)
{
    return card && !o2n_card_pending(card) &&
           __atomic_load_n(&card->raw_pending, __ATOMIC_RELAXED) >= o2n_zram_raw_slots(card) / 2;
}
