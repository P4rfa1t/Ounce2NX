#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define LAB_MIB (1ull << 20)
#define LAB_BLOCK (8 * LAB_MIB)
#define LAB_PROBE (4 * LAB_MIB)
#define LAB_VERSION "1.0.0"
#ifdef O2N_LAB_GUEST
#undef LAB_VERSION
#define LAB_VERSION "3.1.0"
#endif

enum { LAB_FULL, LAB_LONG, LAB_BURST, LAB_PILEUP, LAB_FRAGMENT,
#ifdef O2N_LAB_GUEST
       LAB_RAW, LAB_IO, LAB_HOT, LAB_RENDER, LAB_MAPS, LAB_SOUND, LAB_EDGE, LAB_GAME, LAB_SOAK,
#endif
       LAB_MODE_COUNT };

#ifdef O2N_LAB_GUEST
/* Keep the readers, renderer, DSP and heap worker alive across all 60 legs.
   Change the pressure pattern without starting a fresh process or heap. */
#define LAB_LEG_SECONDS 120u
#define LAB_ROUND_LEGS 15u
#define LAB_ROUNDS 4u
static inline unsigned o2n_lab_workload(unsigned mode, unsigned sec)
{
    static const uint8_t plan[] = {
        LAB_FULL, LAB_BURST, LAB_PILEUP, LAB_FRAGMENT, LAB_RAW, LAB_IO,
        LAB_HOT, LAB_RENDER, LAB_MAPS, LAB_SOUND, LAB_EDGE, LAB_LONG,
        LAB_GAME, LAB_GAME, LAB_GAME,
    };
    _Static_assert(sizeof(plan) == LAB_ROUND_LEGS, "soak schedule");
    return mode == LAB_SOAK ? plan[sec / LAB_LEG_SECONDS % LAB_ROUND_LEGS] : mode;
}
#endif

static inline unsigned o2n_lab_seconds(unsigned mode)
{
#ifdef O2N_LAB_GUEST
    if (mode == LAB_SOAK) return LAB_ROUNDS * LAB_ROUND_LEGS * LAB_LEG_SECONDS;
    if (mode == LAB_GAME) return 900;
    if (mode >= LAB_RAW && mode != LAB_RENDER && mode != LAB_MAPS) return 300;
#endif
    return mode == LAB_FULL ? 120 : mode == LAB_LONG ? 3600 : 600;
}

typedef struct {
    const char *name;
    unsigned left_mib;
    unsigned rotate;
    bool gpu;
} O2nLabLoad;

/* A full two-minute cycle. Leave room for unexpected system activity. */
static inline O2nLabLoad o2n_lab_load(unsigned second, unsigned mode, uint32_t seed)
{
    unsigned t = second % 120;
    uint32_t x = seed ^ (second / 2 * 2654435761u);
    x ^= x >> 16;
#ifdef O2N_LAB_GUEST
    if (mode == LAB_RAW) return (O2nLabLoad){"Dense resources", t % 60 < 50 ? 40 : 640, 5, false};
    if (mode == LAB_IO) return (O2nLabLoad){"RomFS contention", 48, 6, true};
    if (mode == LAB_HOT) return (O2nLabLoad){"Page revisits", 40, 2, false};
    if (mode == LAB_RENDER) return (O2nLabLoad){"NVN rendering", t % 30 < 24 ? 96 : 384, 3, true};
    if (mode == LAB_SOUND) return (O2nLabLoad){"Audio streaming", 80, 4, false};
    if (mode == LAB_EDGE) {
        if (t % 20 < 12) return (O2nLabLoad){"Reserve edge", 16, 4, false};
        return (O2nLabLoad){"Drain and recover", 768, 0, false};
    }
    if (mode == LAB_MAPS || mode == LAB_GAME) {
        if (t >= 114) return (O2nLabLoad){"Unload zones", 0, 0, false};
        if (t % 15 < 4) return (O2nLabLoad){"Zone overlap", mode == LAB_GAME ? 48 : 32, 10, true};
        return (O2nLabLoad){t / 15 % 2 ? "Zone B" : "Zone A", 240 - (t / 15) * 24, 3, true};
    }
#endif
    if (mode == LAB_BURST) t = 16 + second % 16;
    if (mode == LAB_PILEUP) t = 32 + second % 45;
    if (mode == LAB_FRAGMENT) t = 80 + second % 20;
    if (t < 8) return (O2nLabLoad){"Warm up", 1100, 0, false};
    if (t < 16) return (O2nLabLoad){"Steady", 1024, 1, false};
    if (t < 32) return (O2nLabLoad){"Burst / unload", t % 8 < 5 ? 32 : 1024, 0, true};
    if (t < 72) return (O2nLabLoad){"Accumulation", 1040 - (t - 32) * 24, 0, false};
    if (t < 77) return (O2nLabLoad){"Pileup + spike", 16, 0, true};
    if (t < 80) return (O2nLabLoad){"Recovery", 768, 0, false};
    if (t < 90) return (O2nLabLoad){"Fragment / reuse", 64, 8, false};
    if (t < 100) return (O2nLabLoad){"GPU overlap", 36, 4, true};
    if (t < 114) return (O2nLabLoad){"Mixed + SD", 24 + x % 360, 3, !!(x & 1)};
    return (O2nLabLoad){"Full unload", 0, 0, false};
}

/* The probe owns a separate guest mapping and a sparse ZRAM arena. */
typedef struct {
    uint32_t (*map)(uint64_t address, uint64_t size);
    uint32_t (*unmap)(uint64_t address, uint64_t size);
    void (*log)(const char *event, unsigned index, uint64_t bytes, uint32_t rc);
} O2nLabOps;

bool o2n_lab_probe(uint64_t base, FILE *disk, const O2nLabOps *ops, uint32_t seed);
