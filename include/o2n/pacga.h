#pragma once

#include <stdint.h>

typedef struct {
    uint64_t hi; /* QARMA whitening key w0, APGAKey[127:64] */
    uint64_t lo; /* QARMA core key k0, APGAKey[63:0] */
} O2nPacgaKey;

/* FEAT_PACQARMA5 generic PAC. The low 32 result bits are zero. */
uint64_t o2n_pacga_compute(uint64_t value, uint64_t modifier, const O2nPacgaKey *key);

/* Entry used by the rewriter's generated stub (see pacga_asm.s). */
void o2n_pacga_trampoline(void);
