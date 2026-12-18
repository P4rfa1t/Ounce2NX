#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Advisory only. An entry collision forgets heat, never ownership or bytes.
   32 chunks per region; the score decays by one every two seconds. */
#define O2N_HEAT_REGIONS 256u
typedef enum {
    O2N_HEAT_HOT, O2N_HEAT_WARM, O2N_HEAT_COLD, O2N_HEAT_FROZEN,
    O2N_HEAT_PINNED, O2N_HEAT_COUNT
} O2nHeatClass;

typedef struct {
    uint32_t key;
    uint16_t stamp;
    uint8_t score;
} O2nHeatRegion;

typedef struct {
    O2nHeatRegion region[O2N_HEAT_REGIONS];
    uint64_t samples[O2N_HEAT_COUNT];
    uint64_t changed, card_back, card_deferred, cold_saves, cold_bytes;
    uint64_t protected_samples;
    uint32_t recent_count, recent_fast;
    bool protect;
} O2nHeat;

static inline unsigned o2n_heat_density(const O2nHeat *h, uint32_t index, uint16_t now)
{
    uint32_t key = index / 32u + 1;
    const O2nHeatRegion *r = &h->region[key % O2N_HEAT_REGIONS];
    unsigned decay = (uint16_t)(now - r->stamp) / 2u;
    return r->key == key && decay < r->score ? r->score - decay : 0;
}

static inline void o2n_heat_touch(O2nHeat *h, uint32_t index, uint16_t now, unsigned weight)
{
    uint32_t key = index / 32u + 1;
    O2nHeatRegion *r = &h->region[key % O2N_HEAT_REGIONS];
    unsigned score = o2n_heat_density(h, index, now) + weight;
    *r = (O2nHeatRegion){key, now, (uint8_t)(score > 16 ? 16 : score)};
}

/* Cold requires two separated equal hashes. Frozen is a stable cold page
   suitable for spill. Under critical pressure only timing hints relax. */
static inline O2nHeatClass o2n_heat_class(bool pinned, bool cooling, bool equal,
                                         unsigned density, uint16_t age, bool urgent)
{
    if (pinned) {
        return O2N_HEAT_PINNED;
    }
    if (cooling || (!urgent && density >= 6)) {
        return O2N_HEAT_HOT;
    }
    if (!equal || (!urgent && age < (density >= 3 ? 4u : 1u))) {
        return O2N_HEAT_WARM;
    }
    return !density && age >= 15 ? O2N_HEAT_FROZEN : O2N_HEAT_COLD;
}

/* Only matched timestamps train the filter. Hysteresis avoids toggling
   at every pass. No new per-page state or hard exclusion under pressure. */
static inline void o2n_heat_feedback(O2nHeat *h, bool fast)
{
    h->recent_fast += fast;
    if (++h->recent_count == 64) {
        if (h->recent_fast >= 40) {
            h->protect = true;
        } else if (h->recent_fast <= 24) {
            h->protect = false;
        }
        h->recent_fast = h->recent_count = 0;
    }
}

static inline bool o2n_heat_delay(const O2nHeat *h, bool safe, unsigned density, uint16_t age)
{
    return safe && h->protect && age < (density ? 6u : 2u);
}
