#pragma once

#include <stdint.h>

/* Supervisor-only reads. Audio is a subset of video and RomFS scratch is
   launcher storage. Neither is an independent resident root. */
uint64_t o2n_ledger_audio(void);
uint64_t o2n_ledger_video(void);
uint64_t o2n_ledger_arena(void);
uint64_t o2n_ledger_romfs(void);
uint64_t o2n_ledger_lazy(uint64_t *restore);
