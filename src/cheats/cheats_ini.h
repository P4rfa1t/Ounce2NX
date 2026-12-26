#pragma once

#include <stddef.h>

typedef enum {
    O2N_CHEATS_OK,
    O2N_CHEATS_MISSING,
    O2N_CHEATS_INVALID,
    O2N_CHEATS_CONFLICT,
    O2N_CHEATS_IO,
    O2N_CHEATS_NO_MEMORY
} O2nCheatsResult;

typedef struct {
    char *data;
    size_t size;
} O2nCheatsIni;

/* Returned buffers are owned by the caller. On failure, outputs are empty. */
O2nCheatsResult o2n_cheats_read(const char *path, O2nCheatsIni *out);
O2nCheatsResult o2n_cheats_block(const O2nCheatsIni *ini, size_t *start, size_t *end);
O2nCheatsResult o2n_cheats_edit(const O2nCheatsIni *ini, const char *body, O2nCheatsIni *out);

/* Checks one module word against option-bound patches, hooks and code lines. */
int o2n_cheats_conflict(const O2nCheatsIni *ini, const char *module, unsigned long offset);
