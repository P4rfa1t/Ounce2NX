#pragma once

#include "catalog.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    O2N_LIVE_UNAVAILABLE, O2N_LIVE_SCANNING, O2N_LIVE_READY
} O2nCheatLiveState;

typedef struct {
    uint64_t pid, cursor, mapping_end, space_end, address;
    size_t size;
    uint32_t values[O2N_CHEATS_SLOTS];
    unsigned char *buffer;
    int tails_done;
    int exhausted;
} O2nCheatLive;

void o2n_cheats_live_reset(O2nCheatLive *live);
void o2n_cheats_live_close(void);
O2nCheatLiveState o2n_cheats_live_step(O2nCheatLive *live, const O2nCheatProfile *profile);
int o2n_cheats_live_write(O2nCheatLive *live, const O2nCheatProfile *profile,
                          unsigned entry, unsigned level);

#ifdef __cplusplus
}
#endif
