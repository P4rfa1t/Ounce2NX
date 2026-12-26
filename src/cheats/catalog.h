#pragma once

#include <stdint.h>
#include "cheats_ini.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    O2N_CHEATS_ENTRIES = 24,
    O2N_CHEATS_LEVELS = 8,
    O2N_CHEATS_NAME = 96,
    O2N_CHEATS_MAGIC = 16,
    O2N_CHEATS_SLOTS = 64,
    O2N_CHEATS_CONTROL_HEADER = 24
};

typedef struct {
    char label[O2N_CHEATS_NAME];
    char *body;
    uint32_t slot_value;
    int has_value;
} O2nCheatLevel;

typedef struct {
    char id[48], name[O2N_CHEATS_NAME];
    unsigned count;
    int slot;
    O2nCheatLevel levels[O2N_CHEATS_LEVELS];
} O2nCheatEntry;

typedef struct {
    char name[O2N_CHEATS_NAME];
    char magic[O2N_CHEATS_MAGIC];
    unsigned char build_id[32];
    int has_build_id;
    char *startup;
    unsigned count;
    O2nCheatEntry entries[O2N_CHEATS_ENTRIES];
} O2nCheatProfile;

typedef unsigned char O2nCheatSelection[O2N_CHEATS_ENTRIES];

/* Parse into a fresh or released output. Other helpers take a parsed profile. */
O2nCheatsResult o2n_cheats_parse(const O2nCheatsIni *ini, O2nCheatProfile *profile);
void o2n_cheats_free_profile(O2nCheatProfile *profile);
O2nCheatsResult o2n_cheats_load_block(const O2nCheatProfile *profile, const O2nCheatsIni *ini,
                                     O2nCheatSelection selection);
/* A null selection removes the block, including any shared startup patches. */
O2nCheatsResult o2n_cheats_set_block(const O2nCheatProfile *profile, const O2nCheatSelection selection,
                                    const O2nCheatsIni *ini, O2nCheatsIni *out);

/* Returns the size of the entire block, or zero for an incompatible header. */
size_t o2n_cheats_match_control(const O2nCheatProfile *profile, const void *data, size_t size);
int o2n_cheats_slot_address(const O2nCheatProfile *profile, unsigned entry,
                            uint64_t address, size_t size, uint64_t *slot_address);

#ifdef __cplusplus
}
#endif
