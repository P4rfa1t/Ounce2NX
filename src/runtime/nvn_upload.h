#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_UPLOAD_BANK_RECORDS 2048u
#define O2N_UPLOAD_MAX_BYTES 4096u
#define O2N_UPLOAD_SECTORS 128u

typedef struct {
    uint64_t dst, src;
    uint32_t count, flags;
    uint64_t reserved;
} O2nUploadRecord;

/* A workgroup copies up to 256 units. Flag 0 selects 16-byte units with
   an optional word tail in bits 4–5. Flag 1 replaces the source with a fill. */
static inline uint32_t o2n_upload_bytes(const O2nUploadRecord *r)
{
    if (r->count > 256) {
        return 0;
    }
    if (r->flags & 1u) {
        return r->count * 16u + ((r->flags >> 2) & 12u);
    }
    return r->count * 4u;
}

static inline bool o2n_upload_tiled_copy(const O2nUploadRecord *r, uint32_t bytes)
{
    return bytes && bytes <= O2N_UPLOAD_MAX_BYTES && !(r->flags & 2u) &&
           r->src && !((r->src | r->dst | bytes) & (O2N_UPLOAD_SECTORS - 1u));
}
